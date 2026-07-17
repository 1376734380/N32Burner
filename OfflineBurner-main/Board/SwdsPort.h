#ifndef __SWDSPORT_H__
#define __SWDSPORT_H__

#include "SwdsPort_Config.h"
#include "stm32f10x.h"

typedef struct {
    GPIO_TypeDef *swclk_port;
    uint16_t      swclk_pin;
    uint8_t       swclk_bit;
    GPIO_TypeDef *swdio_o_port;
    uint16_t      swdio_o_pin;
    uint8_t       swdio_o_bit;
    GPIO_TypeDef *swdio_i_port;
    uint16_t      swdio_i_pin;
    uint8_t       swdio_i_bit;
    GPIO_TypeDef *nrst_port;
    uint16_t      nrst_pin;
    uint8_t       nrst_bit;
    GPIO_TypeDef *done_port;
    uint16_t      done_pin;
    uint8_t       done_bit;
    uint8_t       has_done_pin;
} SwdsPortPin_t;

extern SwdsPortPin_t           g_swd_active;
extern const SwdsPortPin_t     SwdsPort_Config[SWDS_PORT_COUNT];

void SwdsPort_Init(void);
void SwdsPort_Select(uint8_t port);
void SwdsPort_SetupMask(uint8_t port_mask);
void SwdsPort_ReapplySwdClock(void);
uint8_t SwdsPort_GetActive(void);
void SwdsPort_OffAll(void);
void SwdsPort_DoneSet(uint8_t port, uint8_t level);

#endif /* __SWDSPORT_H__ */
