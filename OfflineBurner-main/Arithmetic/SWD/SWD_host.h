#ifndef SWDHOST_CM_H
#define SWDHOST_CM_H

#include <stdint.h>

#include "flash_blob.h"

typedef enum {
    RESET_HOLD,      // Hold target in reset
    RESET_PROGRAM,   // Reset target and setup for flash programming.
    RESET_RUN,       // Reset target and run normally
    NO_DEBUG,        // Disable debug on running target
    DEBUG,           // Enable debug on running target
    HALT,            // Halt the target without resetting it
    RUN              // Resume the target without resetting it
} TARGET_RESET_STATE;

typedef struct
{
    uint32_t select;
    uint32_t csw;
} DAP_STATE;

typedef struct
{
    uint32_t r[16];
    uint32_t xpsr;
} DEBUG_STATE;

#define SWD_DAP_PORT_MAX 8U

int8_t  swd_init(void);
int8_t  swd_off(void);
int8_t  swd_init_debug(void);
void    swd_dap_port_save(uint8_t port);
void    swd_dap_port_invalidate(uint8_t port);
void    swd_dap_port_invalidate_all(void);
int8_t  swd_resync_debug_port(uint8_t port);
int8_t  swd_read_idcode(uint32_t* id);
int8_t  swd_read_dp(uint8_t adr, uint32_t* val);
int8_t  swd_write_dp(uint8_t adr, uint32_t val);
int8_t  swd_read_ap(uint32_t adr, uint32_t* val);
int8_t  swd_write_ap(uint32_t adr, uint32_t val);
int8_t  swd_read_memory(uint32_t address, uint8_t* data, uint32_t size);
int8_t  swd_write_memory(uint32_t address, uint8_t* data, uint32_t size);

/* Lockstep multi-port write (same address + same data). Reads remain single-port. */
typedef struct {
    uint32_t hit_bytes;
    uint32_t fallback_cnt;
} swd_multi_stats_t;

extern swd_multi_stats_t swd_multi_stats;

void   swd_multi_stats_reset(void);
int8_t swd_write_memory_multi(uint8_t port_mask, uint32_t address, uint8_t *data, uint32_t size,
                              uint8_t *fail_mask_out);

typedef enum {
    SWD_SYSCALL_IDLE = 0,
    SWD_SYSCALL_RUNNING,
    SWD_SYSCALL_DONE,
    SWD_SYSCALL_ERROR,
} swd_syscall_state_t;

int8_t              swd_flash_syscall_launch(const program_syscall_t* sysCallParam, uint32_t entry, uint32_t arg1, uint32_t arg2, uint32_t arg3, uint32_t arg4);
swd_syscall_state_t swd_flash_syscall_poll(int32_t* result_r0);
int32_t             swd_flash_syscall_exec(const program_syscall_t* sysCallParam, uint32_t entry, uint32_t arg1, uint32_t arg2, uint32_t arg3, uint32_t arg4);
void    swd_set_target_reset(uint8_t asserted);
void    swd_batch_nrst_pulse(uint8_t port_mask);
int8_t  swd_set_target_state_hw(TARGET_RESET_STATE state);
int8_t  swd_set_target_state_sw(TARGET_RESET_STATE state);

int8_t swd_write_debug_state(DEBUG_STATE* state);
int8_t swd_wait_until_halted(void);
int8_t swd_wait_until_halted_ex(uint32_t max_retries);
int8_t swd_read_core_register(uint32_t n, uint32_t* val);
int8_t swd_write_core_register(uint32_t n, uint32_t val);

#endif
