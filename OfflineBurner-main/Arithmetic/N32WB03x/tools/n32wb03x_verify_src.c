/*
 * N32WB03x on-target verify stub (Cortex-M0).
 * Build: arm-none-eabi-gcc -mcpu=cortex-m0 -mthumb -Os -nostdlib -ffreestanding \
 *        -Wl,-Ttext=0x20000000 -Wl,--entry=Verify \
 *        -o verify.elf n32wb03x_verify_src.c && arm-none-eabi-objcopy -O binary verify.elf verify.bin
 */
#include <stdint.h>

#define N32WB03X_FLASH_BASE     0x01000000U
#define N32WB03X_ALGO_ADDR      0x20001000U
#define N32WB03X_DATA_BUF       0x20001400U
#define N32WB03X_QFLASH_OFF_READ 0x09U

#define CRC32_POLY 0xEDB88320UL

typedef int32_t (*qflash_read_fn)(uint32_t offset, uint32_t buf, uint32_t len);

static uint32_t crc32_update0(const uint8_t *data, uint32_t length) {
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i;
    uint8_t  bit;

    for (i = 0U; i < length; i++) {
        crc ^= data[i];
        for (bit = 0U; bit < 8U; bit++) {
            if (crc & 1U) {
                crc = (crc >> 1) ^ CRC32_POLY;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ 0xFFFFFFFFU;
}

__attribute__((naked, section(".text.VerifyEntry")))
void VerifyEntry(void) {
    __asm volatile(
        "b Verify\n"
    );
}

uint32_t Verify(uint32_t addr, uint32_t len, uint32_t crc_ptr, uint32_t arg4) {
    (void)arg4;

    uint32_t        offset = addr - N32WB03X_FLASH_BASE;
    uint32_t        rd_len = (len + 3U) & ~3U;
    qflash_read_fn  read   = (qflash_read_fn)(N32WB03X_ALGO_ADDR + N32WB03X_QFLASH_OFF_READ + 1U);
    uint32_t        computed;
    uint32_t        expected;

    if (read(offset, N32WB03X_DATA_BUF, rd_len) != 0) {
        return 0U;
    }

    computed = crc32_update0((const uint8_t *)N32WB03X_DATA_BUF, len);
    expected = *(const uint32_t *)crc_ptr;

    if (computed != expected) {
        return 0U;
    }

    return addr + len;
}
