/**
 * @file N32WB03x_flash.c
 * @brief 通过 SWD 在目标 N32WB03x RAM 中运行 QFlash 算法，实现 Flash 读/写/擦
 *
 * 注意：禁止 swd_read_memory 直接访问 0x01000000 映射区，须走 QFlash Read 算法。
 */
#include "N32WB03x_flash.h"

#include <string.h>

#include "BurnerConfig.h"
#include "SwdsPort_Config.h"
#include "SWD_host.h"
#include "crc.h"
#include "flash_blob.h"

static const uint8_t n32wb03x_bkpt_stub[] = {0x00, 0xBE, 0xFE, 0xE7};

static const program_syscall_t n32wb03x_syscall = {
    N32WB03X_BKPT_ADDR + 1U,
    N32WB03X_DATA_BUF,
    N32WB03X_STACK_TOP,
};

static uint8_t s_n32_inited[SWDS_PORT_COUNT];

typedef struct {
    uint8_t  active;
    uint8_t  seg_count;
    uint32_t addr;
    uint32_t len;
    uint32_t expected_crc[N32_VERIFY_SEG_MAX];
    uint8_t *host_buf;
} n32wb03x_verify_ctx_t;

static n32wb03x_verify_ctx_t s_n32_verify[SWDS_PORT_COUNT];

static n32wb03x_verify_ctx_t *n32wb03x_verify_ctx(uint8_t port) {
    if (port >= SWDS_PORT_COUNT) {
        return NULL;
    }
    return &s_n32_verify[port];
}

static uint32_t n32wb03x_align_up(uint32_t val, uint32_t align) {
    return (val + align - 1U) & ~(align - 1U);
}

/* MEM-AP TAR 自增仅在 1 KB 边界内可靠；DATA_BUF 读回按 1024 B 分段。 */
static int8_t n32wb03x_read_data_buf(uint8_t *data, uint32_t len) {
    uint32_t offset = 0U;

    if ((data == NULL) || (len == 0U)) {
        return -1;
    }

    while (offset < len) {
        uint32_t piece = len - offset;

        if (piece > CONFIG_BUFFER_SIZE) {
            piece = CONFIG_BUFFER_SIZE;
        }
        if (swd_read_memory(N32WB03X_DATA_BUF + offset, data + offset, piece) != 0) {
            return -1;
        }
        offset += piece;
    }
    return 0;
}

static int32_t n32wb03x_qflash_call(uint32_t offset, uint32_t arg1, uint32_t arg2, uint32_t arg3) {
    uint32_t entry = N32WB03X_ALGO_ADDR + offset;

    return swd_flash_syscall_exec(&n32wb03x_syscall, entry, arg1, arg2, arg3, 0);
}

static int32_t n32wb03x_ram_call(uint32_t entry, uint32_t arg1, uint32_t arg2, uint32_t arg3, uint32_t arg4) {
    return swd_flash_syscall_exec(&n32wb03x_syscall, entry, arg1, arg2, arg3, arg4);
}

static int8_t n32wb03x_qflash_call_launch(uint32_t offset, uint32_t arg1, uint32_t arg2, uint32_t arg3) {
    uint32_t entry = N32WB03X_ALGO_ADDR + offset;

    return swd_flash_syscall_launch(&n32wb03x_syscall, entry, arg1, arg2, arg3, 0);
}

void n32wb03x_ctx_set_inited(uint8_t port, uint8_t inited) {
    if (port < SWDS_PORT_COUNT) {
        s_n32_inited[port] = inited;
    }
}

uint8_t n32wb03x_ctx_inited(uint8_t port) {
    if (port >= SWDS_PORT_COUNT) {
        return 0;
    }
    return s_n32_inited[port];
}

int32_t n32wb03x_qflash_init_halt(void) {
    /*
     * 单线 SWD 口（Port1/2/4）优先直接 Halt 运行中的目标，避免 RESET_PROGRAM
     * 复位握手在 18 MHz 下长时间等不到 S_HALT。
     */
    if (swd_set_target_state_hw(HALT) == 0) {
        return 0;
    }
    return swd_set_target_state_hw(RESET_PROGRAM);
}

int32_t n32wb03x_qflash_init_write_bkpt(void) {
    if (swd_write_memory(N32WB03X_BKPT_ADDR, (uint8_t *) n32wb03x_bkpt_stub, sizeof(n32wb03x_bkpt_stub)) != 0) {
        return -1;
    }
    return 0;
}

int32_t n32wb03x_qflash_init_write_algo(void) {
    if (swd_write_memory(N32WB03X_ALGO_ADDR, (uint8_t *) n32wb03x_qflash_bin, N32WB03X_QFLASH_ALGO_SIZE) != 0) {
        return -1;
    }
    return 0;
}

int32_t n32wb03x_qflash_init_write_crc(void) {
    if (swd_write_memory(N32WB03X_VERIFY_ALGO_ADDR,
                          (uint8_t *) n32wb03x_crc_bin,
                          N32WB03X_CRC_BIN_SIZE) != 0) {
        return -1;
    }
    return 0;
}

int32_t n32wb03x_qflash_init(void) {
    uint32_t idcode = 0;

    if (swd_read_idcode(&idcode) != 0) {
        return -1;
    }
    if (idcode != N32WB03X_DPIDR) {
        return -1;
    }
    if (n32wb03x_qflash_init_halt() != 0) {
        return -1;
    }
    if (n32wb03x_qflash_init_write_bkpt() != 0) {
        return -1;
    }
    if (n32wb03x_qflash_init_write_algo() != 0) {
        return -1;
    }
    if (n32wb03x_qflash_init_write_crc() != 0) {
        return -1;
    }

    return 0;
}

int8_t n32wb03x_erase_launch(uint32_t addr) {
    uint32_t offset;

    if ((addr < N32WB03X_FLASH_BASE) ||
        ((addr + N32WB03X_SECTOR_SIZE) > (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return -1;
    }
    if ((addr & (N32WB03X_SECTOR_SIZE - 1U)) != 0U) {
        return -1;
    }

    offset = addr - N32WB03X_FLASH_BASE;
    return n32wb03x_qflash_call_launch(N32WB03X_QFLASH_OFF_ERASE, offset, 0, 0);
}

swd_syscall_state_t n32wb03x_erase_poll(int32_t *result) {
    int32_t             res   = 0;
    swd_syscall_state_t state = swd_flash_syscall_poll(&res);

    if (state != SWD_SYSCALL_DONE) {
        return state;
    }
    if (result != NULL) {
        *result = res;
    }
    if (res != 0) {
        return SWD_SYSCALL_ERROR;
    }
    return SWD_SYSCALL_DONE;
}

int8_t n32wb03x_write_prepare(const uint8_t *data, uint32_t len) {
    return n32wb03x_write_prepare_staged(0U, data, len);
}

int8_t n32wb03x_write_prepare_staged(uint32_t buf_offset, const uint8_t *data, uint32_t len) {
    if ((data == NULL) || (len == 0U) || ((len & 3U) != 0U)) {
        return -1;
    }
    if ((buf_offset + len) > N32WB03X_PROGRAM_CHUNK_SIZE) {
        return -1;
    }
    if (swd_write_memory(N32WB03X_DATA_BUF + buf_offset, (uint8_t *) data, len) != 0) {
        return -1;
    }
    return 0;
}

int8_t n32wb03x_write_prepare_staged_multi(uint8_t port_mask, uint32_t buf_offset,
                                           const uint8_t *data, uint32_t len,
                                           uint8_t *fail_mask_out) {
    if ((data == NULL) || (len == 0U) || ((len & 3U) != 0U)) {
        return -1;
    }
    if ((buf_offset + len) > N32WB03X_PROGRAM_CHUNK_SIZE) {
        return -1;
    }
    return swd_write_memory_multi(port_mask, N32WB03X_DATA_BUF + buf_offset, (uint8_t *) data, len,
                                  fail_mask_out);
}

int8_t n32wb03x_write_launch(uint32_t addr, uint32_t len) {
    uint32_t offset;

    if ((len == 0U) || ((len & 3U) != 0U)) {
        return -1;
    }
    if ((addr < N32WB03X_FLASH_BASE) ||
        ((addr + len) > (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return -1;
    }

    offset = addr - N32WB03X_FLASH_BASE;
    return n32wb03x_qflash_call_launch(N32WB03X_QFLASH_OFF_WRITE, offset, N32WB03X_DATA_BUF, len);
}

swd_syscall_state_t n32wb03x_write_poll(int32_t *result) {
    int32_t             res   = 0;
    swd_syscall_state_t state = swd_flash_syscall_poll(&res);

    if (state != SWD_SYSCALL_DONE) {
        return state;
    }
    if (result != NULL) {
        *result = res;
    }
    if (res != 0) {
        return SWD_SYSCALL_ERROR;
    }
    return SWD_SYSCALL_DONE;
}

int8_t n32wb03x_read_launch(uint32_t addr, uint32_t len) {
    uint32_t offset;

    if ((len == 0U) || ((len & 3U) != 0U)) {
        return -1;
    }
    if ((addr < N32WB03X_FLASH_BASE) ||
        ((addr + len) > (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return -1;
    }

    offset = addr - N32WB03X_FLASH_BASE;
    return n32wb03x_qflash_call_launch(N32WB03X_QFLASH_OFF_READ, offset, N32WB03X_DATA_BUF, len);
}

swd_syscall_state_t n32wb03x_read_poll(int32_t *result) {
    int32_t             res   = 0;
    swd_syscall_state_t state = swd_flash_syscall_poll(&res);

    if (state != SWD_SYSCALL_DONE) {
        return state;
    }
    if (result != NULL) {
        *result = res;
    }
    if (res != 0) {
        return SWD_SYSCALL_ERROR;
    }
    return SWD_SYSCALL_DONE;
}

int8_t n32wb03x_read_finish(uint8_t *data, uint32_t len) {
    if ((data == NULL) || (len == 0U)) {
        return -1;
    }
    return n32wb03x_read_data_buf(data, len);
}

int8_t n32wb03x_verify_launch(uint8_t port, uint32_t addr, uint32_t len,
                              uint32_t expected_crc, uint8_t *host_buf) {
    return n32wb03x_verify_launch_ex(port, addr, len, &expected_crc, 1U, host_buf);
}

int8_t n32wb03x_verify_launch_ex(uint8_t port, uint32_t addr, uint32_t len,
                                 const uint32_t *expected_crc, uint8_t seg_count,
                                 uint8_t *host_buf) {
    uint32_t                rd_len;
    uint32_t                expect_segs;
    n32wb03x_verify_ctx_t  *ctx;

    ctx = n32wb03x_verify_ctx(port);
    expect_segs = (len + CONFIG_BUFFER_SIZE - 1U) / CONFIG_BUFFER_SIZE;
    if ((ctx == NULL) || (host_buf == NULL) || (expected_crc == NULL) || (len == 0U) ||
        (len > N32_VERIFY_CHUNK_SIZE) || (seg_count == 0U) || (seg_count != expect_segs) ||
        (seg_count > N32_VERIFY_SEG_MAX) ||
        (addr < N32WB03X_FLASH_BASE) ||
        ((addr + len) > (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return -1;
    }

    rd_len = n32wb03x_align_up(len, 4U);
    if (n32wb03x_read_launch(addr, rd_len) != 0) {
        return -1;
    }

    ctx->active    = 1U;
    ctx->seg_count = seg_count;
    ctx->addr      = addr;
    ctx->len       = len;
    memcpy(ctx->expected_crc, expected_crc, (size_t) seg_count * sizeof(uint32_t));
    ctx->host_buf  = host_buf;
    return 0;
}

swd_syscall_state_t n32wb03x_verify_poll(uint8_t port, int32_t *result) {
    int32_t                 res      = 0;
    swd_syscall_state_t     state;
    uint32_t                computed;
    n32wb03x_verify_ctx_t  *ctx;

    ctx = n32wb03x_verify_ctx(port);
    if ((ctx == NULL) || (ctx->active == 0U)) {
        return SWD_SYSCALL_ERROR;
    }

    state = n32wb03x_read_poll(&res);
    if (state != SWD_SYSCALL_DONE) {
        return state;
    }
    if (res != 0) {
        ctx->active = 0U;
        return SWD_SYSCALL_ERROR;
    }
    /*
     * 4096 launch 时 host_buf 仅 1024 B：按段从 DATA_BUF+offset 读入再算 CRC，
     * 避免每路 pvPortMalloc(4096)（三路即 12 KB，易触发 BURNER_ERROR_BUFFER）。
     */
    {
        uint32_t offset = 0U;
        uint8_t  seg;

        for (seg = 0U; seg < ctx->seg_count; seg++) {
            uint32_t seg_len = ctx->len - offset;

            if (seg_len > CONFIG_BUFFER_SIZE) {
                seg_len = CONFIG_BUFFER_SIZE;
            }
            if (swd_read_memory(N32WB03X_DATA_BUF + offset, ctx->host_buf, seg_len) != 0) {
                ctx->active = 0U;
                return SWD_SYSCALL_ERROR;
            }
            computed = CRC32_Update(0, ctx->host_buf, seg_len);
            if (computed != ctx->expected_crc[seg]) {
                ctx->active = 0U;
                if (result != NULL) {
                    *result = 0;
                }
                return SWD_SYSCALL_ERROR;
            }
            offset += seg_len;
        }
    }
    ctx->active = 0U;
    if (result != NULL) {
        *result = (int32_t) (ctx->addr + ctx->len);
    }
    return SWD_SYSCALL_DONE;
}

int32_t n32wb03x_read_flash_id(uint32_t *flash_id) {
    if (flash_id == NULL) {
        return -1;
    }
    if (swd_set_target_state_hw(RESET_PROGRAM) != 0) {
        return -1;
    }
    if (swd_write_memory(N32WB03X_BKPT_ADDR, (uint8_t *) n32wb03x_bkpt_stub, sizeof(n32wb03x_bkpt_stub)) != 0) {
        return -1;
    }
    if (swd_write_memory(N32WB03X_RDID_ALGO_ADDR, (uint8_t *) n32wb03x_rdid_bin, N32WB03X_RDID_BIN_SIZE) != 0) {
        return -1;
    }

    *flash_id = (uint32_t) n32wb03x_ram_call(N32WB03X_RDID_ALGO_ADDR + 1U, 0, 0, 0, 0);
    if (*flash_id == 0U || *flash_id == 0xFFFFFFFFU) {
        return -1;
    }

    return 0;
}

int32_t n32wb03x_read(uint32_t addr, uint8_t *data, uint32_t len) {
    uint32_t offset;

    if ((data == NULL) || (len == 0U) || ((len & 3U) != 0U)) {
        return -1;
    }
    if ((addr < N32WB03X_FLASH_BASE) ||
        ((addr + len) > (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return -1;
    }

    offset = addr - N32WB03X_FLASH_BASE;

    while (len > 0U) {
        uint32_t chunk = len;
        int32_t  ret;

        if (chunk > N32WB03X_READ_CHUNK) {
            chunk = N32WB03X_READ_CHUNK;
        }

        ret = n32wb03x_qflash_call(N32WB03X_QFLASH_OFF_READ, offset, N32WB03X_DATA_BUF, chunk);
        if (ret != 0) {
            return -1;
        }
        if (n32wb03x_read_data_buf(data, chunk) != 0) {
            return -1;
        }

        offset += chunk;
        data += chunk;
        len -= chunk;
    }

    return 0;
}

int32_t n32wb03x_write(uint32_t addr, const uint8_t *data, uint32_t len) {
    uint32_t offset;

    if ((data == NULL) || (len == 0U) || ((len & 3U) != 0U)) {
        return -1;
    }
    if ((addr < N32WB03X_FLASH_BASE) ||
        ((addr + len) > (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return -1;
    }

    offset = addr - N32WB03X_FLASH_BASE;

    while (len > 0U) {
        uint32_t chunk = len;
        int32_t  ret;

        if (chunk > N32WB03X_READ_CHUNK) {
            chunk = N32WB03X_READ_CHUNK;
        }

        {
            uint32_t staged = 0U;

            while (staged < chunk) {
                uint32_t piece = chunk - staged;

                if (piece > CONFIG_BUFFER_SIZE) {
                    piece = CONFIG_BUFFER_SIZE;
                }
                if (swd_write_memory(N32WB03X_DATA_BUF + staged,
                                     (uint8_t *) (data + staged),
                                     piece) != 0) {
                    return -1;
                }
                staged += piece;
            }
        }

        ret = n32wb03x_qflash_call(N32WB03X_QFLASH_OFF_WRITE, offset, N32WB03X_DATA_BUF, chunk);
        if (ret != 0) {
            return -1;
        }

        offset += chunk;
        data += chunk;
        len -= chunk;
    }

    return 0;
}

int32_t n32wb03x_erase_sector(uint32_t addr) {
    uint32_t offset;

    if ((addr < N32WB03X_FLASH_BASE) ||
        ((addr + N32WB03X_SECTOR_SIZE) > (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return -1;
    }
    if ((addr & (N32WB03X_SECTOR_SIZE - 1U)) != 0U) {
        return -1;
    }

    offset = addr - N32WB03X_FLASH_BASE;

    if (n32wb03x_qflash_call(N32WB03X_QFLASH_OFF_ERASE, offset, 0, 0) != 0) {
        return -1;
    }

    return 0;
}
