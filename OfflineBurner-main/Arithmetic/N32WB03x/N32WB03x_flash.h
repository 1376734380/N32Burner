#ifndef __N32WB03X_FLASH_H__
#define __N32WB03X_FLASH_H__

#include <stdint.h>

#include "N32WB03x.h"
#include "BurnerConfig.h"
#include "SWD_host.h"

extern const uint8_t n32wb03x_qflash_bin[N32WB03X_QFLASH_ALGO_SIZE];
extern const uint8_t n32wb03x_crc_bin[];
extern const uint8_t n32wb03x_rdid_bin[];

#define N32WB03X_CRC_BIN_SIZE   60U
#define N32WB03X_RDID_BIN_SIZE  160U

int32_t n32wb03x_qflash_init(void);
int32_t n32wb03x_qflash_init_halt(void);
int32_t n32wb03x_qflash_init_write_bkpt(void);
int32_t n32wb03x_qflash_init_write_algo(void);
int32_t n32wb03x_read_flash_id(uint32_t *flash_id);
int32_t n32wb03x_read(uint32_t addr, uint8_t *data, uint32_t len);
int32_t n32wb03x_write(uint32_t addr, const uint8_t *data, uint32_t len);
int32_t n32wb03x_erase_sector(uint32_t addr);

void    n32wb03x_ctx_set_inited(uint8_t port, uint8_t inited);
uint8_t n32wb03x_ctx_inited(uint8_t port);

int8_t              n32wb03x_erase_launch(uint32_t addr);
swd_syscall_state_t n32wb03x_erase_poll(int32_t *result);
int8_t              n32wb03x_write_prepare(const uint8_t *data, uint32_t len);
int8_t              n32wb03x_write_prepare_staged(uint32_t buf_offset, const uint8_t *data, uint32_t len);
int8_t              n32wb03x_write_prepare_staged_multi(uint8_t port_mask, uint32_t buf_offset,
                                                        const uint8_t *data, uint32_t len,
                                                        uint8_t *fail_mask_out);
int8_t              n32wb03x_write_launch(uint32_t addr, uint32_t len);
swd_syscall_state_t n32wb03x_write_poll(int32_t *result);
int8_t              n32wb03x_read_launch(uint32_t addr, uint32_t len);
swd_syscall_state_t n32wb03x_read_poll(int32_t *result);
int8_t              n32wb03x_read_finish(uint8_t *data, uint32_t len);
int8_t              n32wb03x_verify_launch(uint8_t port, uint32_t addr, uint32_t len,
                                           uint32_t expected_crc, uint8_t *host_buf);
int8_t              n32wb03x_verify_launch_ex(uint8_t port, uint32_t addr, uint32_t len,
                                              const uint32_t *expected_crc, uint8_t seg_count,
                                              uint8_t *host_buf);
swd_syscall_state_t n32wb03x_verify_poll(uint8_t port, int32_t *result);

#endif /* __N32WB03X_FLASH_H__ */
