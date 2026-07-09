/**
 * @file N32WB03x_FlashRead.c
 * @brief 读取 N32WB03x QFlash 并解析芯片/分区信息
 */
#include "N32WB03x_FlashRead.h"

#include <string.h>

#include "BurnerConfig.h"
#include "N32WB03x_flash.h"
#include "SWD_host.h"
#include "heap.h"

N32WB03x_ChipInfo_t N32WB03x_ChipInfo;
uint8_t            *N32WB03x_BootsettingBuf = NULL;
uint8_t            *N32WB03x_AppDataBuf    = NULL;

static uint8_t n32wb03x_is_erased(const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        if (data[i] != 0xFFU) {
            return 0;
        }
    }
    return 1;
}

static uint8_t n32wb03x_is_valid_vector(const N32WB03x_Vector_t *vector) {
    if ((vector->stack_pointer == 0xFFFFFFFFU) ||
        (vector->reset_handler == 0xFFFFFFFFU)) {
        return 0;
    }
    if ((vector->stack_pointer < 0x20000000U) ||
        (vector->stack_pointer > 0x2000C000U)) {
        return 0;
    }
    if ((vector->reset_handler < N32WB03X_FLASH_BASE) ||
        (vector->reset_handler >= (N32WB03X_FLASH_BASE + N32WB03X_FLASH_SIZE))) {
        return 0;
    }
    if ((vector->reset_handler & 1U) == 0U) {
        return 0;
    }
    return 1;
}

static void n32wb03x_parse_vector(const uint8_t *raw, N32WB03x_Vector_t *vector) {
    vector->stack_pointer  = (uint32_t) raw[0] |
                             ((uint32_t) raw[1] << 8) |
                             ((uint32_t) raw[2] << 16) |
                             ((uint32_t) raw[3] << 24);
    vector->reset_handler  = (uint32_t) raw[4] |
                             ((uint32_t) raw[5] << 8) |
                             ((uint32_t) raw[6] << 16) |
                             ((uint32_t) raw[7] << 24);
}

static void n32wb03x_set_chip_name(N32WB03x_ChipInfo_t *info) {
    switch (info->qspi_flash_id) {
        case N32WB03X_FLASH_ID_KEQ7:
            strncpy(info->chip_name, "N32WB031KEQ7-1", sizeof(info->chip_name) - 1U);
            break;
        case N32WB03X_FLASH_ID_KEQ6:
            strncpy(info->chip_name, "N32WB031KEQ6", sizeof(info->chip_name) - 1U);
            break;
        default:
            strncpy(info->chip_name, "N32WB03x", sizeof(info->chip_name) - 1U);
            break;
    }
    info->chip_name[sizeof(info->chip_name) - 1U] = '\0';
}

static void n32wb03x_detect_active_bank(N32WB03x_ChipInfo_t *info) {
    info->active_bank      = N32WB03X_BANK_NONE;
    info->active_app_addr  = 0;

    if (info->bootsetting.app1.activation == N32WB03X_ACTIVATION_YES) {
        info->active_bank     = N32WB03X_BANK_APP1;
        info->active_app_addr = info->bootsetting.app1.start_address;
        if (info->active_app_addr == 0U) {
            info->active_app_addr = N32WB03X_APP1_ADDR;
        }
        return;
    }
    if (info->bootsetting.app2.activation == N32WB03X_ACTIVATION_YES) {
        info->active_bank     = N32WB03X_BANK_APP2;
        info->active_app_addr = info->bootsetting.app2.start_address;
        if (info->active_app_addr == 0U) {
            info->active_app_addr = N32WB03X_APP2_ADDR;
        }
        return;
    }
    if (info->bootsetting.ImageUpdate.activation == N32WB03X_ACTIVATION_YES) {
        info->active_bank     = N32WB03X_BANK_IMAGE_UPDATE;
        info->active_app_addr = info->bootsetting.ImageUpdate.start_address;
        if (info->active_app_addr == 0U) {
            info->active_app_addr = N32WB03X_IMAGE_UPDATE_ADDR;
        }
    }
}

static Burner_Error_t n32wb03x_read_vector(uint32_t addr, N32WB03x_Vector_t *vector, uint8_t *valid) {
    uint8_t raw[8];

    if (n32wb03x_read(addr, raw, sizeof(raw)) != 0) {
        return BURNER_ERROR_N32_READ;
    }

    n32wb03x_parse_vector(raw, vector);
    *valid = n32wb03x_is_valid_vector(vector);
    return BURNER_ERROR_NONE;
}

Burner_Error_t N32WB03x_FlashReadRun(uint8_t *work_buf, uint32_t work_buf_size) {
    Burner_Error_t err = BURNER_ERROR_NONE;

    (void) work_buf;
    (void) work_buf_size;

    memset(&N32WB03x_ChipInfo, 0, sizeof(N32WB03x_ChipInfo));

    if (N32WB03x_BootsettingBuf == NULL) {
        N32WB03x_BootsettingBuf = (uint8_t *) pvPortMalloc(N32WB03X_BOOTSETTING_SIZE);
        if (N32WB03x_BootsettingBuf == NULL) {
            return BURNER_ERROR_BUFFER;
        }
    }
    if (N32WB03x_AppDataBuf == NULL) {
        N32WB03x_AppDataBuf = (uint8_t *) pvPortMalloc(N32WB03X_APP_DATA_SIZE);
        if (N32WB03x_AppDataBuf == NULL) {
            return BURNER_ERROR_BUFFER;
        }
    }

    if (swd_read_idcode(&N32WB03x_ChipInfo.dpidr) != 0) {
        return BURNER_ERROR_N32_INIT;
    }
    if (N32WB03x_ChipInfo.dpidr != N32WB03X_DPIDR) {
        return BURNER_ERROR_CHIP_UNKNOWN;
    }

    (void) swd_read_memory(N32WB03X_CPUID_ADDR,
                           (uint8_t *) &N32WB03x_ChipInfo.cpuid,
                           sizeof(N32WB03x_ChipInfo.cpuid));

    if (n32wb03x_read_flash_id(&N32WB03x_ChipInfo.qspi_flash_id) != 0) {
        return BURNER_ERROR_N32_INIT;
    }

    N32WB03x_ChipInfo.flash_size_kb = (uint16_t) (N32WB03X_FLASH_SIZE / 1024U);
    n32wb03x_set_chip_name(&N32WB03x_ChipInfo);

    if (n32wb03x_qflash_init() != 0) {
        return BURNER_ERROR_N32_INIT;
    }

    if (n32wb03x_read(N32WB03X_BOOTSETTING_ADDR,
                      N32WB03x_BootsettingBuf,
                      N32WB03X_BOOTSETTING_SIZE) != 0) {
        return BURNER_ERROR_N32_READ;
    }

    if (n32wb03x_is_erased(N32WB03x_BootsettingBuf, N32WB03X_BOOTSETTING_SIZE) == 0) {
        memcpy(&N32WB03x_ChipInfo.bootsetting,
               N32WB03x_BootsettingBuf,
               sizeof(N32WB03x_ChipInfo.bootsetting));
        N32WB03x_ChipInfo.bootsetting_valid = 1;
        n32wb03x_detect_active_bank(&N32WB03x_ChipInfo);
    }

    if (n32wb03x_read(N32WB03X_APP_DATA_ADDR,
                      N32WB03x_AppDataBuf,
                      N32WB03X_APP_DATA_SIZE) != 0) {
        return BURNER_ERROR_N32_READ;
    }

    err = n32wb03x_read_vector(N32WB03X_MASTERBOOT_ADDR,
                               &N32WB03x_ChipInfo.masterboot_vector,
                               &N32WB03x_ChipInfo.masterboot_valid);
    if (err != BURNER_ERROR_NONE) {
        return err;
    }

    err = n32wb03x_read_vector(N32WB03X_APP1_ADDR,
                               &N32WB03x_ChipInfo.app1_vector,
                               &N32WB03x_ChipInfo.app1_valid);
    if (err != BURNER_ERROR_NONE) {
        return err;
    }

    err = n32wb03x_read_vector(N32WB03X_APP2_ADDR,
                               &N32WB03x_ChipInfo.app2_vector,
                               &N32WB03x_ChipInfo.app2_valid);
    if (err != BURNER_ERROR_NONE) {
        return err;
    }

    err = n32wb03x_read_vector(N32WB03X_IMAGE_UPDATE_ADDR,
                               &N32WB03x_ChipInfo.image_update_vector,
                               &N32WB03x_ChipInfo.image_update_valid);
    if (err != BURNER_ERROR_NONE) {
        return err;
    }

    if (BurnerConfigInfo.AutoRun != 0) {
        swd_set_target_reset(0);
    }

    return BURNER_ERROR_NONE;
}
