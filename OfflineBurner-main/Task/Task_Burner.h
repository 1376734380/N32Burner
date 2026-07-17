#ifndef __TASK_BURNER_H__
#define __TASK_BURNER_H__

#include "SwdsPort_Config.h"
#include "stdlib.h"
#include "stm32f10x.h"

#define BURNER_AUTO_START_TIME (1000 / 100)   // 识别后启动烧录时间
#define BURNER_AUTO_END_TIME   (500 / 100)    // 断开后结束烧录时间

#define BURNER_RETRY_COUNT 2   // 烧录失败重试次数

#define BURNER_LITE_AUTORUN            1
#define BURNER_PARALLEL_NRST_ENABLE    1
#define BURNER_SESSION_CACHE_PERSIST   1

#define BURNER_PORT_COUNT SWDS_PORT_COUNT

typedef enum {
    BURNER_ERROR_NONE = 0,
    BURNER_ERROR_INIT,
    BURNER_ERROR_BUFFER,
    BURNER_ERROR_CHIP_UNKNOWN,
    BURNER_ERROR_N32_INIT,
    BURNER_ERROR_N32_ERASE,
    BURNER_ERROR_N32_WRITE,
    BURNER_ERROR_N32_READ,
    BURNER_ERROR_N32_VERIFY,
} Burner_Error_t;

typedef enum {
    BURNER_STATE_IDLE = 0,
    BURNER_STATE_START,
    BURNER_STATE_READY,
    BURNER_STATE_RUNNING,
    BURNER_STATE_FINISH,
    BURNER_STATE_LOCK,
} Burner_State_t;

typedef struct {
    uint8_t          Online;
    uint8_t          ErrCnt;
    int16_t          StartTimer;
    int16_t          EndTimer;
    Burner_State_t   State;
    Burner_Error_t   Error;
    Burner_Error_t   ErrorList[BURNER_RETRY_COUNT];
    uint8_t*         Buffer;

    struct {
        uint32_t ChipIdcode;
        uint16_t FlashSize;
        uint32_t ProgramSize;
        uint32_t FinishSize;
        uint16_t FinishRate;
        uint32_t FinishTime;
        uint32_t BatchGapMs;
        uint32_t BatchTotalMs;
        uint32_t InitMs;
        uint32_t EraseMs;
        uint32_t ProgMs;
        uint32_t VerifyMs;
        uint32_t StageMs;
        uint32_t ProgRamWriteMs; /* Host 写目标 RAM 累计（含 multi / 单口） */
    } Info;
} BurnerCtrl_t;

extern BurnerCtrl_t BurnerCtrl[BURNER_PORT_COUNT];

void Burner_BatchBegin(uint8_t ready_count);
void Burner_Task(void);
void Burner_DetectionPort(uint8_t port);

#endif   // __TASK_BURNER_H__
