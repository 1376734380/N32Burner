#ifndef __N32WB03X_H__
#define __N32WB03X_H__

#include <stdint.h>

/* SW-DP / 芯片识别 */
#define N32WB03X_DPIDR              0x0BB11477U
#define N32WB03X_CPUID_ADDR         0xE000ED00U

/* QFlash 映射 */
#define N32WB03X_FLASH_BASE         0x01000000U
#define N32WB03X_FLASH_SIZE         0x00080000U   /* 512 KB */
#define N32WB03X_SECTOR_SIZE        0x00001000U   /* 4 KB */
#define N32WB03X_PAGE_SIZE          0x00000100U   /* 256 B */

/* 分区地址（256 KB 官方布局） */
#define N32WB03X_MASTERBOOT_ADDR    0x01000000U
#define N32WB03X_MASTERBOOT_SIZE    0x00002000U
#define N32WB03X_BOOTSETTING_ADDR   0x01002000U
#define N32WB03X_BOOTSETTING_SIZE   0x00001000U
#define N32WB03X_APP_DATA_ADDR      0x01003000U
#define N32WB03X_APP_DATA_SIZE      0x00001000U
#define N32WB03X_APP1_ADDR          0x01004000U
#define N32WB03X_APP1_SIZE          0x0001C000U
#define N32WB03X_APP2_ADDR          0x01020000U
#define N32WB03X_APP2_SIZE          0x0001C000U
#define N32WB03X_IMAGE_UPDATE_ADDR  0x0103C000U
#define N32WB03X_IMAGE_UPDATE_SIZE  0x00004000U

/* Bootsetting 激活标志 */
#define N32WB03X_ACTIVATION_YES     0x00000001U
#define N32WB03X_ACTIVATION_NO      0xFFFFFFFFU

/* 外部 QSPI Flash ID */
#define N32WB03X_FLASH_ID_KEQ7      0x001340C4U
#define N32WB03X_FLASH_ID_KEQ6        0x00136085U

/* 目标 SRAM 布局（烧录器经 SWD 使用） */
#define N32WB03X_VERIFY_ALGO_ADDR   0x20000000U   /* 片内 CRC 校验例程（verify blob） */
#define N32WB03X_EXPECTED_CRC_ADDR  0x20000400U   /* 期望 CRC，与 STM32 program_buffer 同址 */
#define N32WB03X_BKPT_ADDR          0x20000F00U
#define N32WB03X_ALGO_ADDR          0x20001000U
#define N32WB03X_RDID_ALGO_ADDR     0x20000800U
#define N32WB03X_DATA_BUF           0x20001400U
#define N32WB03X_STACK_TOP          0x2000B800U

/* QFlash RAM 算法函数偏移（相对 N32WB03X_ALGO_ADDR） */
#define N32WB03X_QFLASH_OFF_READ    0x09U
#define N32WB03X_QFLASH_OFF_ERASE   0xA1U
#define N32WB03X_QFLASH_OFF_WRITE   0x135U
#define N32WB03X_QFLASH_ALGO_SIZE   0x324U

/* QFlash 单次 Write/Read 块上限（SDK 仅要求 4 字节对齐；DATA_BUF 向上可用约 41 KB） */
#define N32WB03X_PROGRAM_CHUNK_SIZE 4096U
#define N32WB03X_READ_CHUNK           N32WB03X_PROGRAM_CHUNK_SIZE

/* SDK ns_dfu_boot.h 中的 Bootsetting 结构 */
typedef struct {
    uint32_t start_address;
    uint32_t size;
    uint32_t crc;
    uint32_t version;
    uint32_t activation;
    uint32_t reserve[5];
} N32WB03x_Bank_t;

typedef struct {
    uint32_t crc;
    uint32_t master_boot_force_update;
    N32WB03x_Bank_t app1;
    N32WB03x_Bank_t app2;
    N32WB03x_Bank_t ImageUpdate;
    uint8_t public_key[64];
} N32WB03x_Bootsetting_t;

typedef struct {
    uint32_t stack_pointer;
    uint32_t reset_handler;
} N32WB03x_Vector_t;

typedef enum {
    N32WB03X_BANK_NONE = 0,
    N32WB03X_BANK_APP1,
    N32WB03X_BANK_APP2,
    N32WB03X_BANK_IMAGE_UPDATE,
} N32WB03x_ActiveBank_t;

typedef struct {
    uint32_t              dpidr;
    uint32_t              cpuid;
    uint32_t              qspi_flash_id;
    uint16_t              flash_size_kb;
    char                  chip_name[24];

    N32WB03x_Bootsetting_t bootsetting;
    N32WB03x_ActiveBank_t  active_bank;
    uint32_t               active_app_addr;

    N32WB03x_Vector_t      masterboot_vector;
    N32WB03x_Vector_t      app1_vector;
    N32WB03x_Vector_t      app2_vector;
    N32WB03x_Vector_t      image_update_vector;

    uint8_t                masterboot_valid;
    uint8_t                app1_valid;
    uint8_t                app2_valid;
    uint8_t                image_update_valid;
    uint8_t                bootsetting_valid;
} N32WB03x_ChipInfo_t;

#endif /* __N32WB03X_H__ */
