#ifndef __N32WB03X_FLASHREAD_H__
#define __N32WB03X_FLASHREAD_H__

#include "N32WB03x.h"
#include "Task_Burner.h"

/* 供 IAR Watch 调试：Bootsetting / APP Data 原始扇区数据 */
extern uint8_t *N32WB03x_BootsettingBuf;
extern uint8_t *N32WB03x_AppDataBuf;
extern N32WB03x_ChipInfo_t N32WB03x_ChipInfo;

Burner_Error_t N32WB03x_FlashReadRun(uint8_t *work_buf, uint32_t work_buf_size);

#endif /* __N32WB03X_FLASHREAD_H__ */
