#include "Task_Burner.h"

#include "BurnerConfig.h"
#include "FlashLayout.h"
#include "crc.h"
#include "N32WB03x.h"
#include "N32WB03x_flash.h"
#include "SPI_Flash.h"
#include "SWD_host.h"
#include "SwdsPort.h"
#include "SwdsPort_Bitbang.h"
#include "buzzer.h"
#include "heap.h"
#include "hw_config.h"
#include "led.h"

#include <string.h>

extern uint32_t SysTick_Get(void);

BurnerCtrl_t BurnerCtrl[BURNER_PORT_COUNT];

static uint8_t *s_port_buffer[BURNER_PORT_COUNT];
static uint8_t  s_burner_inited = 0;

/* PROG_SPI_READ substep: full SPI+prepare+launch vs launch-only after multi prepare */
#define BR_PROG_SUB_FULL   0U
#define BR_PROG_SUB_LAUNCH 1U

typedef enum {
    BR_STEP_ENTRY = 0,
    BR_STEP_READ_ID,
    BR_STEP_FLASH_INIT,
    BR_STEP_ERASE,
    BR_STEP_ERASE_POLL,
    BR_STEP_PROG_SPI_READ,
    BR_STEP_PROG_POLL,
    BR_STEP_VERIFY_SPI,
    BR_STEP_VERIFY_POLL,
    BR_STEP_AUTORUN,
} BurnerRunStep_t;

typedef enum {
    BR_STEP_RESULT_YIELD = 0,
    BR_STEP_RESULT_FAIL,
    BR_STEP_RESULT_DONE,
} BurnerStepResult_t;

typedef struct {
    BurnerRunStep_t step;
    BurnerRunStep_t step_retry;
    uint8_t         substep;
    uint8_t         chip_erase;
    uint32_t        flash_addr;
    uint32_t        flash_end;
    uint32_t        prog_chunk;
    uint32_t        prog_write_cnt;
    uint32_t        prog_target_addr;
    uint32_t        tick_start;
    uint32_t        tick_init_done;
    uint32_t        tick_erase_done;
    uint32_t        tick_verify_start;
#if BURNER_N32_VERIFY_CRC_CACHE
    uint8_t   n32_exp_crc_valid;
    uint16_t  n32_exp_crc_seg_count;
    uint32_t *n32_exp_crc_1k;
#endif
} BurnerRunCtx_t;

typedef struct {
    uint8_t  valid;
    uint32_t chip_idcode;
    uint32_t file_size;
    uint32_t file_address;
} BurnerSessionCache_t;

static BurnerSessionCache_t s_session_cache;
static BurnerRunCtx_t       s_run_ctx[BURNER_PORT_COUNT];
static uint8_t              s_active_mask;
static uint8_t              s_rr_cursor;
static uint8_t              s_swd_init_port;
static uint8_t              s_batch_mask;
static uint8_t              s_batch_wave_mask;
static uint32_t             s_batch_last_finish_tick;
static uint32_t             s_batch_start_tick;
static uint8_t              s_batch_timing_active;

static uint32_t Burner_ProgramAlignUp(uint32_t val, uint32_t align) {
    return (val + align - 1U) & ~(align - 1U);
}

static uint32_t Burner_AlignUp(uint32_t val, uint32_t align) {
    return (val + align - 1U) & ~(align - 1U);
}

static uint32_t Burner_N32ResolveFlashAddr(uint32_t flash_addr) {
    if (flash_addr == 0x08000000U) {
        return N32WB03X_APP1_ADDR;
    }
    return flash_addr;
}

static Burner_Error_t Burner_N32ProgramBlock(BurnerCtrl_t *ctrl, uint32_t rw_cnt,
                                             uint32_t target_addr, uint32_t file_addr,
                                             uint32_t file_base_offset,
                                             uint32_t *exp_crc_cache, uint16_t *exp_crc_seg_count) {
    uint32_t offset = 0U;

    while (offset < rw_cnt) {
        uint32_t piece = rw_cnt - offset;
        uint32_t stage_len;

        if (piece > CONFIG_BUFFER_SIZE) {
            piece = CONFIG_BUFFER_SIZE;
        }
        SPI_FLASH_Read(ctrl->Buffer, file_addr + offset, piece);
#if BURNER_N32_VERIFY_CRC_CACHE
        if ((exp_crc_cache != NULL) && (exp_crc_seg_count != NULL)) {
            uint32_t seg_idx = (file_base_offset + offset) / CONFIG_BUFFER_SIZE;

            if (seg_idx < N32_MAX_FILE_CRC_SEGS) {
                exp_crc_cache[seg_idx] = CRC32_Update(0, ctrl->Buffer, piece);
                if ((seg_idx + 1U) > *exp_crc_seg_count) {
                    *exp_crc_seg_count = (uint16_t) (seg_idx + 1U);
                }
            }
        }
#endif
        stage_len = piece;
        if ((offset + piece) >= rw_cnt) {
            stage_len = Burner_ProgramAlignUp(piece, 4U);
            if (stage_len > piece) {
                memset(ctrl->Buffer + piece, 0xFF, stage_len - piece);
            }
        }
        if (n32wb03x_write_prepare_staged(offset, ctrl->Buffer, stage_len) != 0) {
            return BURNER_ERROR_N32_WRITE;
        }
        offset += piece;
    }
    {
        uint32_t write_cnt = Burner_ProgramAlignUp(rw_cnt, 4U);

        if (n32wb03x_write_launch(target_addr, write_cnt) != 0) {
            return BURNER_ERROR_N32_WRITE;
        }
    }
    return BURNER_ERROR_NONE;
}

#if BURNER_N32_VERIFY_CRC_CACHE
static uint32_t Burner_N32VerifyChunkSize(uint32_t remaining) {
    if (remaining > N32_VERIFY_CHUNK_SIZE) {
        return N32_VERIFY_CHUNK_SIZE;
    }
    return remaining;
}

static void Burner_N32ExpCrcCacheReset(BurnerRunCtx_t *ctx) {
    if (ctx->n32_exp_crc_1k != NULL) {
        vPortFree(ctx->n32_exp_crc_1k);
        ctx->n32_exp_crc_1k = NULL;
    }
    ctx->n32_exp_crc_valid     = 0U;
    ctx->n32_exp_crc_seg_count = 0U;
}

static uint8_t Burner_N32ExpCrcCacheEnsure(BurnerRunCtx_t *ctx, uint32_t program_size) {
    uint32_t need_bytes;
    uint16_t need_segs;

    if (ctx->n32_exp_crc_1k != NULL) {
        return 1U;
    }
    need_segs = (uint16_t) ((program_size + CONFIG_BUFFER_SIZE - 1U) / CONFIG_BUFFER_SIZE);
    if (need_segs > N32_MAX_FILE_CRC_SEGS) {
        need_segs = N32_MAX_FILE_CRC_SEGS;
    }
    if (need_segs == 0U) {
        return 0U;
    }
    need_bytes = (uint32_t) need_segs * sizeof(uint32_t);
    ctx->n32_exp_crc_1k = pvPortMalloc(need_bytes);
    if (ctx->n32_exp_crc_1k == NULL) {
        return 0U;
    }
    ctx->n32_exp_crc_valid     = 0U;
    ctx->n32_exp_crc_seg_count = 0U;
    return 1U;
}

static uint8_t Burner_N32ExpCrcCacheHit(const BurnerRunCtx_t *ctx, uint32_t file_offset,
                                        uint32_t len, uint32_t *expected_crc, uint8_t *seg_count) {
    uint32_t seg_off = 0U;
    uint8_t  seg     = 0U;

    if ((ctx == NULL) || (expected_crc == NULL) || (seg_count == NULL) ||
        (ctx->n32_exp_crc_1k == NULL) || (ctx->n32_exp_crc_valid == 0U) || (len == 0U)) {
        return 0U;
    }

    while (seg_off < len) {
        uint32_t piece   = len - seg_off;
        uint32_t seg_idx;

        if (piece > CONFIG_BUFFER_SIZE) {
            piece = CONFIG_BUFFER_SIZE;
        }
        seg_idx = (file_offset + seg_off) / CONFIG_BUFFER_SIZE;
        if (seg_idx >= ctx->n32_exp_crc_seg_count) {
            return 0U;
        }
        expected_crc[seg] = ctx->n32_exp_crc_1k[seg_idx];
        seg++;
        seg_off += piece;
    }

    *seg_count = seg;
    return 1U;
}
#endif

static void Burner_SessionCacheClear(void) {
    s_session_cache.valid = 0;
}

static void Burner_SessionCacheSaveN32(BurnerCtrl_t *ctrl) {
    s_session_cache.valid        = 1;
    s_session_cache.chip_idcode  = ctrl->Info.ChipIdcode;
    s_session_cache.file_size    = BurnerConfigInfo.FileSize;
    s_session_cache.file_address = BurnerConfigInfo.FlashAddress;
}

static uint8_t Burner_SessionCacheConfigMatches(void) {
    return (s_session_cache.valid != 0) &&
           (BurnerConfigInfo.FileSize == s_session_cache.file_size) &&
           (BurnerConfigInfo.FileAddress == s_session_cache.file_address);
}

static uint8_t Burner_N32SessionCacheMatches(BurnerCtrl_t *ctrl) {
    return (s_session_cache.valid != 0) &&
           (ctrl->Info.ChipIdcode == s_session_cache.chip_idcode) &&
           (BurnerConfigInfo.FileSize == s_session_cache.file_size) &&
           (BurnerConfigInfo.FileAddress == s_session_cache.file_address);
}

static uint8_t Burner_BatchActiveMask(void) {
    if (s_batch_mask != 0) {
        return s_batch_mask;
    }
    return s_batch_wave_mask;
}

static uint8_t Burner_BatchFirstPort(void) {
    uint8_t mask = Burner_BatchActiveMask();

    for (uint8_t p = 0; p < BURNER_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if ((mask & (1U << p)) != 0) {
            return p;
        }
    }
    return BURNER_PORT_COUNT;
}

static uint8_t Burner_UseFastPath(uint8_t port) {
    if ((s_session_cache.valid == 0) || (s_batch_mask == 0)) {
        return 0;
    }
    if (port == Burner_BatchFirstPort()) {
        return 0;
    }
    return ((s_batch_mask & (1U << port)) != 0) ? 1U : 0U;
}

static void Burner_FinishBeep(uint8_t any_fail) {
    if (any_fail == 0U) {
        Beep(300);
        LED_Off(ERR);
    } else {
        Beep(2000);
        LED_On(ERR);
    }
}

static void Burner_WaveEndCheck(void) {
    uint8_t wave_mask = s_batch_wave_mask;
    uint8_t any_fail  = 0;
    uint8_t p;

    if (wave_mask == 0) {
        return;
    }
    for (p = 0; p < BURNER_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if ((wave_mask & (1U << p)) == 0) {
            continue;
        }
        if ((BurnerCtrl[p].State == BURNER_STATE_START) ||
            (BurnerCtrl[p].State == BURNER_STATE_RUNNING)) {
            return;
        }
    }

    for (p = 0; p < BURNER_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if ((wave_mask & (1U << p)) == 0) {
            continue;
        }
        if (BurnerCtrl[p].Error != BURNER_ERROR_NONE) {
            any_fail = 1;
            break;
        }
    }

    if (s_batch_timing_active != 0) {
        uint32_t total = SysTick_Get() - s_batch_start_tick;

        s_batch_timing_active = 0;
        for (p = 0; p < BURNER_PORT_COUNT; p++) {
            if (!SWDS_PORT_ENABLED(p)) {
                continue;
            }
            if ((wave_mask & (1U << p)) != 0) {
                BurnerCtrl[p].Info.BatchTotalMs = total;
            }
        }
    }

    Burner_FinishBeep(any_fail);

    s_batch_mask      = 0;
    s_batch_wave_mask = 0;
    s_active_mask     = 0;
}

void Burner_BatchBegin(uint8_t ready_count) {
    uint8_t p;

    s_batch_mask             = 0;
    s_batch_wave_mask        = 0;
    s_batch_last_finish_tick = 0;
    s_batch_timing_active    = 0;

    if (ready_count == 0) {
        Burner_SessionCacheClear();
        return;
    }

    s_batch_start_tick    = SysTick_Get();
    s_batch_timing_active = 1;
    swd_multi_stats_reset();

    for (p = 0; p < BURNER_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if (BurnerCtrl[p].State == BURNER_STATE_START) {
            s_batch_wave_mask               |= (1U << p);
            BurnerCtrl[p].Info.BatchTotalMs  = 0;
        }
    }

    if (ready_count <= 1) {
#if BURNER_SESSION_CACHE_PERSIST
        if (Burner_SessionCacheConfigMatches() == 0U) {
            Burner_SessionCacheClear();
        }
#else
        Burner_SessionCacheClear();
#endif
        return;
    }

    s_batch_mask = s_batch_wave_mask;
}

static void Burner_InitPorts(void) {
    if (s_burner_inited != 0) {
        return;
    }
    for (uint8_t i = 0; i < BURNER_PORT_COUNT; i++) {
        BurnerCtrl[i].StartTimer = BURNER_AUTO_START_TIME;
        BurnerCtrl[i].EndTimer   = BURNER_AUTO_END_TIME;
    }
    s_burner_inited = 1;
}

static void Burner_LockAllPorts(void) {
    for (uint8_t i = 0; i < BURNER_PORT_COUNT; i++) {
        BurnerCtrl[i].State = BURNER_STATE_LOCK;
    }
    s_batch_mask             = 0;
    s_batch_wave_mask        = 0;
    s_batch_last_finish_tick = 0;
    s_batch_timing_active    = 0;
    s_active_mask            = 0;
    s_swd_init_port          = 0xFF;
    swd_dap_port_invalidate_all();
    Burner_SessionCacheClear();
}

void Burner_DetectionPort(uint8_t port) {
    BurnerCtrl_t *ctrl = &BurnerCtrl[port];

    if (!SWDS_PORT_ENABLED(port)) {
        return;
    }

    if (ctrl->State == BURNER_STATE_RUNNING) {
        return;
    }

    if (swd_init_debug() == 0) {
        ctrl->Online = (swd_read_idcode(&ctrl->Info.ChipIdcode) == 0);
    } else {
        ctrl->Online = 0;
    }

    switch (ctrl->State) {
        case BURNER_STATE_IDLE:
            if (ctrl->Online != 0) {
                if (ctrl->StartTimer > 0) {
                    ctrl->StartTimer--;
                } else {
                    ctrl->State = BURNER_STATE_READY;
                    if (BurnerConfigInfo.AutoBurner == 0) {
                        Beep(50);
                    }
                }
            } else {
                ctrl->StartTimer = BURNER_AUTO_START_TIME;
            }
            ctrl->EndTimer = BURNER_AUTO_END_TIME;
            break;
        case BURNER_STATE_READY:
            if (ctrl->Online == 0) {
                ctrl->State = BURNER_STATE_IDLE;
                SwdsPort_DoneSet(port, 0);
            } else if (BurnerConfigInfo.AutoBurner != 0) {
                ctrl->State = BURNER_STATE_START;
            }
            break;
        case BURNER_STATE_FINISH:
            if (ctrl->Online == 0) {
                if (ctrl->EndTimer > 0) {
                    ctrl->EndTimer--;
                } else {
                    ctrl->State = BURNER_STATE_IDLE;
                    SwdsPort_DoneSet(port, 0);
                }
            } else {
                ctrl->EndTimer = BURNER_AUTO_END_TIME;
            }
            break;
        case BURNER_STATE_LOCK:
            if (USB_StateGet() == 0) {
                ctrl->State = BURNER_STATE_IDLE;
                SwdsPort_DoneSet(port, 0);
            }
            ctrl->StartTimer = BURNER_AUTO_START_TIME;
            ctrl->EndTimer   = BURNER_AUTO_END_TIME;
            break;
        default:
            break;
    }
}

static void Burner_RunCtxClear(uint8_t port) {
#if BURNER_N32_VERIFY_CRC_CACHE
    Burner_N32ExpCrcCacheReset(&s_run_ctx[port]);
#endif
    memset(&s_run_ctx[port], 0, sizeof(s_run_ctx[port]));
    n32wb03x_ctx_set_inited(port, 0);
}

static void Burner_RunFail(uint8_t port, Burner_Error_t error) {
    BurnerCtrl_t   *ctrl = &BurnerCtrl[port];
    BurnerRunCtx_t *ctx  = &s_run_ctx[port];

    if ((error != BURNER_ERROR_BUFFER) &&
        (error != BURNER_ERROR_NONE) &&
        (ctrl->ErrCnt <= BURNER_RETRY_COUNT)) {
        ctrl->ErrorList[ctrl->ErrCnt] = error;
        ctrl->Error                   = BURNER_ERROR_NONE;
        ctrl->ErrCnt++;
        ctx->substep = 0;
        ctx->step    = ctx->step_retry;
        return;
    }

    if (error == BURNER_ERROR_NONE) {
        SwdsPort_DoneSet(port, 1);
        if (s_batch_mask != 0) {
            Burner_SessionCacheSaveN32(ctrl);
        }
    } else {
        ctrl->Error = error;
        LED_On(ERR);
        SwdsPort_DoneSet(port, 0);
        Burner_SessionCacheClear();
    }

    ctrl->EndTimer        = BURNER_AUTO_END_TIME;
    ctrl->State           = BURNER_STATE_FINISH;
    ctrl->Info.FinishTime = SysTick_Get() - ctx->tick_start;
    if ((s_batch_wave_mask & (1U << port)) != 0) {
        s_batch_last_finish_tick = SysTick_Get();
    }
    Burner_RunCtxClear(port);
    if ((s_batch_wave_mask & (1U << port)) != 0) {
        Burner_WaveEndCheck();
    } else {
        Burner_FinishBeep(error != BURNER_ERROR_NONE);
    }
}

static void Burner_PrepareEraseRange(uint8_t port) {
    BurnerCtrl_t   *ctrl = &BurnerCtrl[port];
    BurnerRunCtx_t *ctx  = &s_run_ctx[port];
    uint32_t        flash_addr;

    if (ctx->tick_init_done == 0U) {
        ctx->tick_init_done = SysTick_Get();
        ctrl->Info.InitMs   = ctx->tick_init_done - ctx->tick_start;
    }

    ctx->chip_erase = BurnerConfigInfo.ChipErase;
    flash_addr      = Burner_N32ResolveFlashAddr(BurnerConfigInfo.FlashAddress);

    if (ctx->chip_erase != 0) {
        ctx->flash_addr = N32WB03X_FLASH_BASE;
        ctx->flash_end  = N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE;
    } else {
        ctx->flash_addr = flash_addr & ~(N32WB03X_SECTOR_SIZE - 1U);
        ctx->flash_end  = Burner_AlignUp(flash_addr + ctrl->Info.ProgramSize,
                                         N32WB03X_SECTOR_SIZE);
    }
    ctx->step = BR_STEP_ERASE;
}

static void Burner_PrepareProgram(uint8_t port) {
    BurnerCtrl_t   *ctrl = &BurnerCtrl[port];
    BurnerRunCtx_t *ctx  = &s_run_ctx[port];
    uint32_t        now  = SysTick_Get();

    if (ctx->tick_init_done == 0U) {
        ctx->tick_init_done = now;
        ctrl->Info.InitMs   = now - ctx->tick_start;
        ctrl->Info.EraseMs  = 0U;
    } else {
        ctrl->Info.EraseMs = now - ctx->tick_init_done;
    }
    ctx->tick_erase_done = now;

    ctrl->Info.FinishSize = 0;
    ctrl->Info.FinishRate = 0;
#if BURNER_N32_VERIFY_CRC_CACHE
    Burner_N32ExpCrcCacheReset(ctx);
    if (BurnerConfigInfo.Verify != 0U) {
        (void) Burner_N32ExpCrcCacheEnsure(ctx, ctrl->Info.ProgramSize);
    }
#endif
    LED_On(RUN);
    ctx->step = BR_STEP_PROG_SPI_READ;
}

static uint8_t Burner_SwdEnsureReady(uint8_t port, uint8_t poll_only) {
    if (s_swd_init_port == port) {
        return 1U;
    }

    if (s_swd_init_port != 0xFF && s_swd_init_port != port) {
        swd_dap_port_save(s_swd_init_port);
    }

    if (poll_only != 0U) {
        if (swd_resync_debug_port(port) == 0) {
            s_swd_init_port = port;
            return 1U;
        }
        if (swd_init_debug() != 0) {
            return 0U;
        }
        s_swd_init_port = port;
        swd_dap_port_save(port);
        return 1U;
    }

    if (swd_init_debug() != 0) {
        return 0U;
    }

    s_swd_init_port = port;
    swd_dap_port_save(port);
    return 1U;
}

static uint8_t Burner_InSyscallPoll(const BurnerRunCtx_t *ctx) {
    switch (ctx->step) {
        case BR_STEP_ERASE_POLL:
        case BR_STEP_PROG_POLL:
        case BR_STEP_VERIFY_POLL:
            return 1U;
        default:
            return 0U;
    }
}

static void Burner_TargetAutorunReset(void) {
    swd_set_target_reset(0);
}

static BurnerStepResult_t Burner_RunStep(uint8_t port) {
    BurnerCtrl_t   *ctrl = &BurnerCtrl[port];
    BurnerRunCtx_t *ctx  = &s_run_ctx[port];
    int32_t         syscall_res;

    if (ctx->step != BR_STEP_ENTRY) {
        uint8_t swd_poll_only = Burner_InSyscallPoll(ctx);

#if BURNER_LITE_AUTORUN
        if (ctx->step == BR_STEP_AUTORUN) {
            swd_poll_only = 1U;
        }
#endif
        if (swd_poll_only != 0) {
            if (s_swd_init_port != port) {
                if (Burner_SwdEnsureReady(port, 1U) == 0) {
                    Burner_RunFail(port, BURNER_ERROR_INIT);
                    return BR_STEP_RESULT_FAIL;
                }
            }
        } else if (Burner_SwdEnsureReady(port, 0U) == 0) {
            Burner_RunFail(port, BURNER_ERROR_INIT);
            return BR_STEP_RESULT_FAIL;
        }
    }

    switch (ctx->step) {
        case BR_STEP_ENTRY: {
            uint32_t tick = SysTick_Get();

            ctrl->State  = BURNER_STATE_RUNNING;
            ctrl->Error  = BURNER_ERROR_NONE;
            ctrl->ErrCnt = 0;
            SwdsPort_DoneSet(port, 0);
            memset(&ctrl->ErrorList, 0, sizeof(ctrl->ErrorList));
            memset(&ctrl->Info, 0, sizeof(ctrl->Info));
            if ((Burner_BatchActiveMask() & (1U << port)) != 0 &&
                (port != Burner_BatchFirstPort()) &&
                (s_batch_last_finish_tick != 0)) {
                ctrl->Info.BatchGapMs = tick - s_batch_last_finish_tick;
            }

            LED_Off(ERR);
            if (s_port_buffer[port] == NULL) {
                s_port_buffer[port] = pvPortMalloc(CONFIG_BUFFER_SIZE);
                if (s_port_buffer[port] == NULL) {
                    Burner_RunFail(port, BURNER_ERROR_BUFFER);
                    return BR_STEP_RESULT_FAIL;
                }
            }
            ctrl->Buffer           = s_port_buffer[port];
            ctx->tick_start        = tick;
            ctx->tick_init_done    = 0;
            ctx->tick_erase_done   = 0;
            ctx->tick_verify_start = 0;
            ctx->step_retry        = BR_STEP_READ_ID;
            ctrl->Info.ProgramSize = BurnerConfigInfo.FileSize;
            if (port == Burner_BatchFirstPort()) {
                Beep(150);
            }
            ctx->step = BR_STEP_READ_ID;
            return BR_STEP_RESULT_YIELD;
        }

        case BR_STEP_READ_ID:
            if (swd_read_idcode(&ctrl->Info.ChipIdcode) != 0) {
                Burner_RunFail(port, BURNER_ERROR_INIT);
                return BR_STEP_RESULT_FAIL;
            }
            if (ctrl->Info.ChipIdcode != N32WB03X_DPIDR) {
                Burner_RunFail(port, BURNER_ERROR_CHIP_UNKNOWN);
                return BR_STEP_RESULT_FAIL;
            }
            ctrl->Info.FlashSize = (uint16_t) (N32WB03X_FLASH_SIZE / 1024U);
            if (BurnerConfigInfo.FileSize == 0 || BurnerConfigInfo.FileAddress == 0) {
                Burner_RunFail(port, BURNER_ERROR_INIT);
                return BR_STEP_RESULT_FAIL;
            }
            if (port == Burner_BatchFirstPort()) {
                if (s_batch_mask != 0) {
                    Burner_SessionCacheSaveN32(ctrl);
                }
            } else if (Burner_UseFastPath(port) != 0) {
                if (Burner_N32SessionCacheMatches(ctrl) == 0) {
                    Burner_SessionCacheClear();
                }
            }
#if BURNER_SESSION_CACHE_PERSIST
            else if (Burner_N32SessionCacheMatches(ctrl) == 0) {
                Burner_SessionCacheClear();
            }
#endif
            ctx->step    = BR_STEP_FLASH_INIT;
            ctx->substep = 0;
            return BR_STEP_RESULT_YIELD;

        case BR_STEP_FLASH_INIT:
            if (n32wb03x_qflash_init_halt() != 0) {
                Burner_RunFail(port, BURNER_ERROR_N32_INIT);
                return BR_STEP_RESULT_FAIL;
            }
            if (n32wb03x_qflash_init_write_bkpt() != 0) {
                Burner_RunFail(port, BURNER_ERROR_N32_INIT);
                return BR_STEP_RESULT_FAIL;
            }
            if (n32wb03x_qflash_init_write_algo() != 0) {
                Burner_RunFail(port, BURNER_ERROR_N32_INIT);
                return BR_STEP_RESULT_FAIL;
            }
            n32wb03x_ctx_set_inited(port, 1);
            Burner_PrepareEraseRange(port);
            return BR_STEP_RESULT_YIELD;

        case BR_STEP_ERASE:
            LED_On(RUN);
            if (ctx->flash_addr >= ctx->flash_end) {
                LED_Off(RUN);
                Burner_PrepareProgram(port);
                return BR_STEP_RESULT_YIELD;
            }
            if (n32wb03x_erase_launch(ctx->flash_addr) != 0) {
                LED_Off(RUN);
                Burner_RunFail(port, BURNER_ERROR_N32_ERASE);
                return BR_STEP_RESULT_FAIL;
            }
            ctx->step = BR_STEP_ERASE_POLL;
            return BR_STEP_RESULT_YIELD;

        case BR_STEP_ERASE_POLL: {
            swd_syscall_state_t st = n32wb03x_erase_poll(&syscall_res);

            if (st == SWD_SYSCALL_RUNNING) {
                return BR_STEP_RESULT_YIELD;
            }
            if (st != SWD_SYSCALL_DONE) {
                LED_Off(RUN);
                Burner_RunFail(port, BURNER_ERROR_N32_ERASE);
                return BR_STEP_RESULT_FAIL;
            }
            ctx->flash_addr += N32WB03X_SECTOR_SIZE;
            LED_OnOff(RUN);
            ctx->step = BR_STEP_ERASE;
            return BR_STEP_RESULT_YIELD;
        }

        case BR_STEP_PROG_SPI_READ: {
            uint32_t       rw_cnt;
            Burner_Error_t prog_err;
            uint32_t       target_addr;
            uint32_t       stage_t0;

            if (ctrl->Info.ProgramSize <= ctrl->Info.FinishSize) {
                if (ctrl->Info.ProgMs == 0U) {
                    ctrl->Info.ProgMs = SysTick_Get() - ctx->tick_erase_done;
                }
                if (BurnerConfigInfo.Verify != 0) {
                    ctrl->Info.FinishSize  = 0;
                    ctrl->Info.FinishRate  = 0;
                    ctx->tick_verify_start = SysTick_Get();
                    ctx->step              = BR_STEP_VERIFY_SPI;
                    return BR_STEP_RESULT_YIELD;
                }
                if (BurnerConfigInfo.AutoRun != 0) {
                    ctx->step = BR_STEP_AUTORUN;
                } else {
                    Burner_RunFail(port, BURNER_ERROR_NONE);
                    return BR_STEP_RESULT_DONE;
                }
                return BR_STEP_RESULT_YIELD;
            }

#if BURNER_SWD_MULTI_WRITE_ENABLE
            /*��������˵ײ��·д����ǰ��Burner_TryMultiProgPrepare���־��Ѿ�����SPI��д��RAM��*/
            if (ctx->substep == BR_PROG_SUB_LAUNCH) {
              //����ֻ��Ҫ����launch,����¼Ŀ�����Ƭ��дFlash����
                if (n32wb03x_write_launch(ctx->prog_target_addr, ctx->prog_write_cnt) != 0) {
                    ctx->substep = BR_PROG_SUB_FULL;
                    Burner_RunFail(port, BURNER_ERROR_N32_WRITE);
                    return BR_STEP_RESULT_FAIL;
                }
                ctx->substep = BR_PROG_SUB_FULL;
                ctx->step    = BR_STEP_PROG_POLL;
                return BR_STEP_RESULT_YIELD;
            }
#endif

            if ((ctrl->Info.ProgramSize - ctrl->Info.FinishSize) > N32_PROGRAM_CHUNK_SIZE) {
                rw_cnt = N32_PROGRAM_CHUNK_SIZE;
            } else {
                rw_cnt = ctrl->Info.ProgramSize - ctrl->Info.FinishSize;
            }
            ctx->prog_chunk       = rw_cnt;
            ctx->prog_write_cnt   = Burner_AlignUp(rw_cnt, 4U);
            target_addr           = Burner_N32ResolveFlashAddr(
                BurnerConfigInfo.FlashAddress + ctrl->Info.FinishSize);
            ctx->prog_target_addr = target_addr;
            stage_t0              = SysTick_Get();
#if BURNER_N32_VERIFY_CRC_CACHE
            if (BurnerConfigInfo.Verify != 0U) {
                if ((ctx->n32_exp_crc_1k == NULL) &&
                    (Burner_N32ExpCrcCacheEnsure(ctx, ctrl->Info.ProgramSize) == 0U)) {
                    Burner_RunFail(port, BURNER_ERROR_BUFFER);
                    return BR_STEP_RESULT_FAIL;
                }
                prog_err = Burner_N32ProgramBlock(
                    ctrl, rw_cnt, target_addr,
                    BurnerConfigInfo.FileAddress + ctrl->Info.FinishSize,
                    ctrl->Info.FinishSize,
                    ctx->n32_exp_crc_1k, &ctx->n32_exp_crc_seg_count);
                if (prog_err == BURNER_ERROR_NONE) {
                    ctx->n32_exp_crc_valid = 1U;
                }
            } else
#endif
            {
                prog_err = Burner_N32ProgramBlock(
                    ctrl, rw_cnt, target_addr,
                    BurnerConfigInfo.FileAddress + ctrl->Info.FinishSize,
                    ctrl->Info.FinishSize, NULL, NULL);
            }
            {
                uint32_t dt = SysTick_Get() - stage_t0;

                ctrl->Info.StageMs += dt;
                ctrl->Info.ProgRamWriteMs += dt;
            }
            if (prog_err != BURNER_ERROR_NONE) {
                Burner_RunFail(port, prog_err);
                return BR_STEP_RESULT_FAIL;
            }
            ctx->step = BR_STEP_PROG_POLL;
            return BR_STEP_RESULT_YIELD;
        }

        case BR_STEP_PROG_POLL: {
            swd_syscall_state_t st = n32wb03x_write_poll(&syscall_res);

            if (st == SWD_SYSCALL_RUNNING) {
                return BR_STEP_RESULT_YIELD;
            }
            if (st != SWD_SYSCALL_DONE) {
                Burner_RunFail(port, BURNER_ERROR_N32_WRITE);
                return BR_STEP_RESULT_FAIL;
            }
            ctrl->Info.FinishSize += ctx->prog_chunk;
            ctrl->Info.FinishRate =
                (uint16_t) (ctrl->Info.FinishSize * 1000U / ctrl->Info.ProgramSize);
            LED_OnOff(RUN);
            ctx->step = BR_STEP_PROG_SPI_READ;
            return BR_STEP_RESULT_YIELD;
        }

        case BR_STEP_VERIFY_SPI: {
            uint32_t rw_cnt;
            uint32_t t_addr;
            uint32_t n32_addr;

            if (ctrl->Info.ProgramSize <= ctrl->Info.FinishSize) {
                if (ctrl->Info.VerifyMs == 0U) {
                    ctrl->Info.VerifyMs = SysTick_Get() - ctx->tick_verify_start;
                }
#if BURNER_N32_VERIFY_CRC_CACHE
                Burner_N32ExpCrcCacheReset(ctx);
#endif
                if (BurnerConfigInfo.AutoRun != 0) {
                    ctx->step = BR_STEP_AUTORUN;
                } else {
                    Burner_RunFail(port, BURNER_ERROR_NONE);
                    return BR_STEP_RESULT_DONE;
                }
                return BR_STEP_RESULT_YIELD;
            }

#if BURNER_N32_VERIFY_CHUNK_ALIGN
            rw_cnt = Burner_N32VerifyChunkSize(ctrl->Info.ProgramSize - ctrl->Info.FinishSize);
#else
            if ((ctrl->Info.ProgramSize - ctrl->Info.FinishSize) > CONFIG_BUFFER_SIZE) {
                rw_cnt = CONFIG_BUFFER_SIZE;
            } else {
                rw_cnt = ctrl->Info.ProgramSize - ctrl->Info.FinishSize;
            }
#endif
#if BURNER_N32_VERIFY_CHUNK_ALIGN
            {
                uint32_t expected_crc[N32_VERIFY_SEG_MAX];
                uint8_t  seg_count = 0U;
                uint32_t seg_off   = 0U;

                t_addr   = BurnerConfigInfo.FlashAddress + ctrl->Info.FinishSize;
                n32_addr = Burner_N32ResolveFlashAddr(t_addr);
#if BURNER_N32_VERIFY_CRC_CACHE
                if (Burner_N32ExpCrcCacheHit(ctx, ctrl->Info.FinishSize, rw_cnt,
                                             expected_crc, &seg_count) == 0U)
#endif
                {
                    while (seg_off < rw_cnt) {
                        uint32_t piece = rw_cnt - seg_off;

                        if (piece > CONFIG_BUFFER_SIZE) {
                            piece = CONFIG_BUFFER_SIZE;
                        }
                        SPI_FLASH_Read(ctrl->Buffer,
                                       BurnerConfigInfo.FileAddress + ctrl->Info.FinishSize + seg_off,
                                       piece);
                        expected_crc[seg_count] = CRC32_Update(0, ctrl->Buffer, piece);
                        seg_count++;
                        seg_off += piece;
                    }
                }

                ctx->prog_chunk       = rw_cnt;
                ctx->prog_target_addr = n32_addr;
                if (n32wb03x_verify_launch_ex(port, n32_addr, rw_cnt, expected_crc, seg_count,
                                              ctrl->Buffer) != 0) {
                    Burner_RunFail(port, BURNER_ERROR_N32_READ);
                    return BR_STEP_RESULT_FAIL;
                }
            }
#else
            {
                uint32_t expected_crc;

                t_addr   = BurnerConfigInfo.FlashAddress + ctrl->Info.FinishSize;
                n32_addr = Burner_N32ResolveFlashAddr(t_addr);
                SPI_FLASH_Read(ctrl->Buffer,
                               BurnerConfigInfo.FileAddress + ctrl->Info.FinishSize,
                               rw_cnt);
                expected_crc = CRC32_Update(0, ctrl->Buffer, rw_cnt);
                ctx->prog_chunk       = rw_cnt;
                ctx->prog_target_addr = n32_addr;
                if (n32wb03x_verify_launch(port, n32_addr, rw_cnt, expected_crc,
                                          ctrl->Buffer) != 0) {
                    Burner_RunFail(port, BURNER_ERROR_N32_READ);
                    return BR_STEP_RESULT_FAIL;
                }
            }
#endif
            ctx->substep = 1;
            ctx->step    = BR_STEP_VERIFY_POLL;
            return BR_STEP_RESULT_YIELD;
        }

        case BR_STEP_VERIFY_POLL: {
            swd_syscall_state_t st = n32wb03x_verify_poll(port, &syscall_res);

            if (st == SWD_SYSCALL_RUNNING) {
                return BR_STEP_RESULT_YIELD;
            }
            if (st != SWD_SYSCALL_DONE) {
                Burner_RunFail(port, BURNER_ERROR_N32_VERIFY);
                return BR_STEP_RESULT_FAIL;
            }
            if ((uint32_t) syscall_res != (ctx->prog_target_addr + ctx->prog_chunk)) {
                Burner_RunFail(port, BURNER_ERROR_N32_VERIFY);
                return BR_STEP_RESULT_FAIL;
            }
            ctrl->Info.FinishSize += ctx->prog_chunk;
            ctrl->Info.FinishRate =
                (uint16_t) (ctrl->Info.FinishSize * 1000U / ctrl->Info.ProgramSize);
            if ((ctrl->Info.FinishSize & 0x1000U) == 0U) {
                LED_OnOff(RUN);
            }
            ctx->substep = 0;
            ctx->step    = BR_STEP_VERIFY_SPI;
            return BR_STEP_RESULT_YIELD;
        }

        case BR_STEP_AUTORUN:
            Burner_TargetAutorunReset();
            Burner_RunFail(port, BURNER_ERROR_NONE);
            return BR_STEP_RESULT_DONE;

        default:
            Burner_RunFail(port, BURNER_ERROR_INIT);
            return BR_STEP_RESULT_FAIL;
    }
}

static uint8_t Burner_SchedNextPort(void) {
    uint8_t p;
    uint8_t i;

    for (i = 0; i < BURNER_PORT_COUNT; i++) {
        p = (uint8_t) ((s_rr_cursor + i) % BURNER_PORT_COUNT);
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if ((s_active_mask & (1U << p)) != 0) {
            s_rr_cursor = (uint8_t) ((p + 1U) % BURNER_PORT_COUNT);
            return p;
        }
    }
    return BURNER_PORT_COUNT;
}

static void Burner_SchedStart(void) {
    uint8_t p;

    s_active_mask   = (uint8_t) (s_batch_wave_mask & SWDS_PORT_ENABLE_MASK);
    s_rr_cursor     = 0;
    s_swd_init_port = 0xFF;
    swd_dap_port_invalidate_all();

#if BURNER_PARALLEL_NRST_ENABLE
    if (s_active_mask != 0U) {
        swd_batch_nrst_pulse(s_active_mask);
    }
#endif

    for (p = 0; p < BURNER_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if ((s_active_mask & (1U << p)) == 0) {
            continue;
        }
        Burner_RunCtxClear(p);
        s_run_ctx[p].step       = BR_STEP_ENTRY;
        s_run_ctx[p].step_retry = BR_STEP_READ_ID;
    }
}

#define BURNER_INTERLEAVE_MAX_BURST 64U

#if BURNER_SWD_MULTI_WRITE_ENABLE
/*
 * ��̶����ϣ�����дĿ�� RAM����һ�οɶ�� lockstep�������� Init/����/launch/У�飩��
 * �� ��2 �����߿�ͬ���� PROG_SPI_READ���� FinishSize ��ͬ��ͬһ�ļ�ƫ�ƣ�ʱ��
 * SPI ֻ��һ��̼����� lockstep д���Ŀ�� RAM����󽫸��ڱ�Ϊ BR_PROG_SUB_LAUNCH��
 * �ɺ��� Burner_RunStep ִֻ�� write_launch��launch �������ǵ��� SWD����
 * ʧ���򲻸� substep���� tick ���������ԭ���� Burner_N32ProgramBlock��
 */
static void Burner_TryMultiProgPrepare(void) {
    uint8_t  p;
    uint8_t  ref_port = 0xFF;
    uint32_t ref_fs   = 0U;
    uint8_t  cand_mask = 0U;
    uint8_t  eligible;
    uint8_t  shared_port;
    uint8_t *shared;
    uint32_t rw_cnt;
    uint32_t offset;
    uint32_t file_addr;
    uint32_t target_addr;
    uint32_t t0;
    uint32_t dt;
    uint8_t  fail_mask = 0U;

    /*
     * ֻ����ͬʱ������Щ�����Ŀڣ�
     * - �ڱ��� s_active_mask �״̬ RUNNING
     * - ������ BR_STEP_PROG_SPI_READ
     * - substep == BR_PROG_SUB_FULL����û�� multi ׼������
     * - ��������û����
     * - FinishSize ��ο�����ͬ��ͬһ�ļ�ƫ�ƣ�����дͬһ���ݣ�
     */
    for (p = 0U; p < BURNER_PORT_COUNT; p++) {
        BurnerCtrl_t  *ctrl;
        BurnerRunCtx_t *ctx;

        if ((s_active_mask & (1U << p)) == 0U) {
            continue;
        }
        ctrl = &BurnerCtrl[p];
        ctx  = &s_run_ctx[p];
        if (ctrl->State != BURNER_STATE_RUNNING) {
            continue;
        }
        if (ctx->step != BR_STEP_PROG_SPI_READ) {
            continue;
        }
        if (ctx->substep != BR_PROG_SUB_FULL) {
            continue;
        }
        if (ctrl->Info.ProgramSize <= ctrl->Info.FinishSize) {
            continue;
        }
        if (ref_port == 0xFF) {
            ref_port = p;
            ref_fs   = ctrl->Info.FinishSize;
        }
        if (ctrl->Info.FinishSize != ref_fs) {
            continue;
        }
        cand_mask |= (uint8_t) (1U << p);
    }

    eligible = SwdsPort_MultiWriteEligibleMask(cand_mask);
    /*
     * ������ 2 �����߿ڣ�Port0 ˫�߻ᱻ�޵�����ֱ�ӷ��أ�
     * �� tick ���ߺ���ĵ��ڽ�����
     */
    if (SwdsPort_MaskPopcount(eligible) < 2U) {
        return;
    }

    /* ѡһ�� eligible �ڵ� Buffer ��Ϊ SPI ���������壨����������ͬ������ÿ�ڸ����� */
    shared_port = 0xFF;
    for (p = 0U; p < BURNER_PORT_COUNT; p++) {
        if (((eligible >> p) & 1U) != 0U) {
            shared_port = p;
            break;
        }
    }
    if ((shared_port >= BURNER_PORT_COUNT) || (s_port_buffer[shared_port] == NULL)) {
        return;
    }
    shared = s_port_buffer[shared_port];

     /* ���ο���ʣ�೤��ȷ�������С������ N32_PROGRAM_CHUNK_SIZE�����Լ� SPI/Ŀ���ַ */
    {
        BurnerCtrl_t *ref = &BurnerCtrl[shared_port];

        if ((ref->Info.ProgramSize - ref->Info.FinishSize) > N32_PROGRAM_CHUNK_SIZE) {
            rw_cnt = N32_PROGRAM_CHUNK_SIZE;
        } else {
            rw_cnt = ref->Info.ProgramSize - ref->Info.FinishSize;
        }
        file_addr   = BurnerConfigInfo.FileAddress + ref->Info.FinishSize;
        target_addr = Burner_N32ResolveFlashAddr(BurnerConfigInfo.FlashAddress + ref->Info.FinishSize);
    }

     /* multi дǰ����� Select + ��֤ SWD �Ự�������˴����ǵ���·���� */
    for (p = 0U; p < BURNER_PORT_COUNT; p++) {
        if (((eligible >> p) & 1U) == 0U) {
            continue;
        }
        SwdsPort_Select(p);
        if (Burner_SwdEnsureReady(p, 0U) == 0U) {
            return;
        }
    }

    /*
     * �� CONFIG_BUFFER_SIZE �ֶΣ�SPI ��һ�� ������ѡ������� CRC ���� ��
     * ĩ�� 4 �ֽڶ����� 0xFF �� lockstep д���Ŀ�� DATA_BUF��
     * ��һ�ֶ� multi ʧ�������η��������� LAUNCH�����˵���·����
     */
    t0     = SysTick_Get();
    offset = 0U;
    while (offset < rw_cnt) {
        uint32_t piece = rw_cnt - offset;
        uint32_t stage_len;

        if (piece > CONFIG_BUFFER_SIZE) {
            piece = CONFIG_BUFFER_SIZE;
        }
        SPI_FLASH_Read(shared, file_addr + offset, piece);

#if BURNER_N32_VERIFY_CRC_CACHE
        if (BurnerConfigInfo.Verify != 0U) {
            for (p = 0U; p < BURNER_PORT_COUNT; p++) {
                BurnerRunCtx_t *ctx;

                if (((eligible >> p) & 1U) == 0U) {
                    continue;
                }
                ctx = &s_run_ctx[p];
                if ((ctx->n32_exp_crc_1k == NULL) &&
                    (Burner_N32ExpCrcCacheEnsure(ctx, BurnerCtrl[p].Info.ProgramSize) == 0U)) {
                    return;
                }
                {
                    uint32_t seg_idx = (BurnerCtrl[p].Info.FinishSize + offset) / CONFIG_BUFFER_SIZE;

                    if (seg_idx < N32_MAX_FILE_CRC_SEGS) {
                        ctx->n32_exp_crc_1k[seg_idx] = CRC32_Update(0, shared, piece);
                        if ((seg_idx + 1U) > ctx->n32_exp_crc_seg_count) {
                            ctx->n32_exp_crc_seg_count = (uint16_t) (seg_idx + 1U);
                        }
                    }
                }
            }
        }
#endif

        stage_len = piece;
        if ((offset + piece) >= rw_cnt) {
            stage_len = Burner_ProgramAlignUp(piece, 4U);
            if (stage_len > piece) {
                memset(shared + piece, 0xFF, stage_len - piece);
            }
        }

        fail_mask = 0U;
        if (n32wb03x_write_prepare_staged_multi(eligible, offset, shared, stage_len, &fail_mask) !=
            0) {
            s_swd_init_port = 0xFF;
            return;
        }
        offset += piece;
    }

    /*
     * �ɹ�����¼��������������ڱ�Ϊ BR_PROG_SUB_LAUNCH��
     * ���� RunStep �� PROG_SPI_READ ��ֻ�� write_launch�������ظ� SPI/д RAM��
     */
    dt = SysTick_Get() - t0;
    for (p = 0U; p < BURNER_PORT_COUNT; p++) {
        BurnerRunCtx_t *ctx;

        if (((eligible >> p) & 1U) == 0U) {
            continue;
        }
        ctx                     = &s_run_ctx[p];
        ctx->prog_chunk         = rw_cnt;
        ctx->prog_write_cnt     = Burner_AlignUp(rw_cnt, 4U);
        ctx->prog_target_addr   = target_addr;
        ctx->substep            = BR_PROG_SUB_LAUNCH;
        BurnerCtrl[p].Info.ProgRamWriteMs += dt;
        BurnerCtrl[p].Info.StageMs += dt;
#if BURNER_N32_VERIFY_CRC_CACHE
        if (BurnerConfigInfo.Verify != 0U) {
            ctx->n32_exp_crc_valid = 1U;
        }
#endif
    }
    s_swd_init_port = 0xFF;
}
#endif /* BURNER_SWD_MULTI_WRITE_ENABLE */

static void Burner_TaskInterleave(void) {
    uint8_t active_count = 0;
    uint8_t burst        = 0;
    uint8_t progressed;
    uint8_t p;

#if BURNER_SWD_MULTI_WRITE_ENABLE
    Burner_TryMultiProgPrepare();
#endif

    for (p = 0; p < BURNER_PORT_COUNT; p++) {
        if ((s_active_mask & (1U << p)) != 0) {
            active_count++;
        }
    }

    do {
        uint8_t i;

        progressed = 0;

        for (i = 0; i < active_count; i++) {
            uint8_t         port = Burner_SchedNextPort();
            BurnerRunCtx_t *ctx;
            BurnerRunStep_t prev_step;
            uint8_t         prev_substep;
            uint8_t         was_polling;

            if (port >= BURNER_PORT_COUNT) {
                break;
            }

            ctx          = &s_run_ctx[port];
            prev_step    = ctx->step;
            prev_substep = ctx->substep;
            was_polling  = Burner_InSyscallPoll(ctx);

            SwdsPort_Select(port);
            (void) Burner_RunStep(port);

            if (BurnerCtrl[port].State == BURNER_STATE_FINISH) {
                s_active_mask &= ~(1U << port);
                progressed = 1;
                continue;
            }

            if (!(was_polling &&
                  (ctx->step == prev_step) &&
                  (ctx->substep == prev_substep))) {
                progressed = 1;
            }
        }

        burst++;
    } while ((progressed != 0) && (s_active_mask != 0) &&
             (burst < BURNER_INTERLEAVE_MAX_BURST));

    if (s_active_mask == 0) {
        s_swd_init_port = 0xFF;
        swd_dap_port_invalidate_all();
        SwdsPort_OffAll();
    }
}

static uint8_t Burner_CountStartPorts(void) {
    uint8_t start_count = 0;
    uint8_t p;

    for (p = 0; p < BURNER_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if (BurnerCtrl[p].State == BURNER_STATE_START) {
            start_count++;
        }
    }
    return start_count;
}

void Burner_Task(void) {
    uint8_t p;
    uint8_t start_count;

    Burner_InitPorts();

    /*�����ʱ����USBģʽ*/
    if (USB_StateGet() != 0) {
        Burner_LockAllPorts();//��������SWD�ڣ���ֹͣ�κ�SWD����
        return;
    }

    /*������Ѿ�������¼���̵Ŀ�*/
    if (s_active_mask != 0) {
        Burner_TaskInterleave();//�����ƽ�������¼��ÿһ�ڵĲ���
        return;
    }

    /*����п��Կ�ʼ��¼�Ŀ�*/
    start_count = Burner_CountStartPorts();
    if (start_count != 0) {
        Burner_BatchBegin(start_count);
        Burner_SchedStart();
        return;
    }

    /*���һ�ָ�SWD�ڵ�״̬*/
    for (p = 0; p < BURNER_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        SwdsPort_Select(p);
        Burner_DetectionPort(p);
    }

    /*������μ�ⷢ�����µĿ�ʼ��¼�Ŀ�*/
    start_count = Burner_CountStartPorts();
    if (start_count != 0) {
        Burner_BatchBegin(start_count);
        Burner_SchedStart();
    }
}
