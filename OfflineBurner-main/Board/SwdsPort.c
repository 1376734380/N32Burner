#include "SwdsPort.h"

#include <stddef.h>

#include "DAP_config.h"
#include "DAP.h"
#include "stm32f10x_gpio.h"

const SwdsPortPin_t SwdsPort_Config[SWDS_PORT_COUNT] = {
    SWDS_PORT_ENTRY(SWDS0_SWCLK_PORT, SWDS0_SWCLK_PIN, SWDS0_SWCLK_BIT,
                    SWDS0_SWDIO_O_PORT, SWDS0_SWDIO_O_PIN, SWDS0_SWDIO_O_BIT,
                    SWDS0_SWDIO_I_PORT, SWDS0_SWDIO_I_PIN, SWDS0_SWDIO_I_BIT,
                    SWDS0_nRST_PORT, SWDS0_nRST_PIN, SWDS0_nRST_BIT,
                    (GPIO_TypeDef *)0, 0, 0, 0),
    SWDS_PORT_ENTRY(SWDS1_SWCLK_PORT, SWDS1_SWCLK_PIN, SWDS1_SWCLK_BIT,
                    SWDS1_SWDIO_O_PORT, SWDS1_SWDIO_O_PIN, SWDS1_SWDIO_O_BIT,
                    SWDS1_SWDIO_I_PORT, SWDS1_SWDIO_I_PIN, SWDS1_SWDIO_I_BIT,
                    SWDS1_nRST_PORT, SWDS1_nRST_PIN, SWDS1_nRST_BIT,
                    SWDS1_DONE_PORT, SWDS1_DONE_PIN, SWDS1_DONE_BIT, 1),
    SWDS_PORT_ENTRY(SWDS2_SWCLK_PORT, SWDS2_SWCLK_PIN, SWDS2_SWCLK_BIT,
                    SWDS2_SWDIO_O_PORT, SWDS2_SWDIO_O_PIN, SWDS2_SWDIO_O_BIT,
                    SWDS2_SWDIO_I_PORT, SWDS2_SWDIO_I_PIN, SWDS2_SWDIO_I_BIT,
                    SWDS2_nRST_PORT, SWDS2_nRST_PIN, SWDS2_nRST_BIT,
                    SWDS2_DONE_PORT, SWDS2_DONE_PIN, SWDS2_DONE_BIT, 1),
    SWDS_PORT_ENTRY(SWDS3_SWCLK_PORT, SWDS3_SWCLK_PIN, SWDS3_SWCLK_BIT,
                    SWDS3_SWDIO_O_PORT, SWDS3_SWDIO_O_PIN, SWDS3_SWDIO_O_BIT,
                    SWDS3_SWDIO_I_PORT, SWDS3_SWDIO_I_PIN, SWDS3_SWDIO_I_BIT,
                    SWDS3_nRST_PORT, SWDS3_nRST_PIN, SWDS3_nRST_BIT,
                    SWDS3_DONE_PORT, SWDS3_DONE_PIN, SWDS3_DONE_BIT, 1),
    SWDS_PORT_ENTRY(SWDS4_SWCLK_PORT, SWDS4_SWCLK_PIN, SWDS4_SWCLK_BIT,
                    SWDS4_SWDIO_O_PORT, SWDS4_SWDIO_O_PIN, SWDS4_SWDIO_O_BIT,
                    SWDS4_SWDIO_I_PORT, SWDS4_SWDIO_I_PIN, SWDS4_SWDIO_I_BIT,
                    SWDS4_nRST_PORT, SWDS4_nRST_PIN, SWDS4_nRST_BIT,
                    SWDS4_DONE_PORT, SWDS4_DONE_PIN, SWDS4_DONE_BIT, 1),
};

SwdsPortPin_t g_swd_active;

static uint8_t s_active_port = 0xFF;

static uint8_t SwdsPort_IsSingleLine(const SwdsPortPin_t *cfg) {
    return ((cfg->swdio_o_port == cfg->swdio_i_port) &&
            (cfg->swdio_o_pin == cfg->swdio_i_pin))
               ? 1U
               : 0U;
}

static void SwdsPort_ApplySwdClock(const SwdsPortPin_t *cfg) {
    if (SwdsPort_IsSingleLine(cfg) != 0U) {
        DAP_SetSWJClock(DAP_SINGLE_LINE_SWJ_CLOCK);
    } else {
        DAP_SetSWJClock(DAP_DEFAULT_SWJ_CLOCK);
    }
}

static void SwdsPort_DoneGpioInit(const SwdsPortPin_t *cfg) {
    if ((cfg == NULL) || (cfg->has_done_pin == 0)) {
        return;
    }

    DAP_GPIO_SetMode(cfg->done_port, cfg->done_bit, DAP_GPIO_MODE_OUT);
    cfg->done_port->BRR = cfg->done_pin;
}

void SwdsPort_DoneSet(uint8_t port, uint8_t level) {
    const SwdsPortPin_t *cfg;

    if (port >= SWDS_PORT_COUNT) {
        return;
    }

    cfg = &SwdsPort_Config[port];
    if (cfg->has_done_pin == 0) {
        return;
    }

    if (level != 0) {
        cfg->done_port->BSRR = cfg->done_pin;
    } else {
        cfg->done_port->BRR = cfg->done_pin;
    }
}

void SwdsPort_OffAll(void) {
    for (uint8_t i = 0; i < SWDS_PORT_COUNT; i++) {
        if (!SWDS_PORT_ENABLED(i)) {
            continue;
        }
        g_swd_active = SwdsPort_Config[i];
        PORT_OFF();
    }
    s_active_port = 0xFF;
}

void SwdsPort_Select(uint8_t port) {
    if (port >= SWDS_PORT_COUNT) {
        return;
    }
    if (s_active_port == port) {
        return;
    }

    if (s_active_port < SWDS_PORT_COUNT) {
        PORT_OFF();
    }

    g_swd_active = SwdsPort_Config[port];
    s_active_port  = port;
    SwdsPort_ApplySwdClock(&g_swd_active);
    PORT_SWD_SETUP();
}

/*
 * Configure SWD pins on every port in mask without High-Z'ing siblings.
 * Used by lockstep multi-write. Leaves s_active_port invalid (0xFF) so the
 * next SwdsPort_Select() always re-applies a single active port.
 */
void SwdsPort_SetupMask(uint8_t port_mask) {
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        g_swd_active = SwdsPort_Config[p];
        PORT_SWD_SETUP();
    }
    s_active_port = 0xFF;
}

void SwdsPort_ReapplySwdClock(void) {
    SwdsPort_ApplySwdClock(&g_swd_active);
}

uint8_t SwdsPort_GetActive(void) {
    return s_active_port;
}

void SwdsPort_Init(void) {
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB |
                               RCC_APB2Periph_GPIOC,
                           ENABLE);

    /*
     * Port1 使用 PA15(JTDI) / PB3(JTDO) / PB4(JNTRST+STA)，须关闭 JTAG-DP 释放为 GPIO。
     * 保留 SW-DP（PA13/14）以便必要时仍可调试本机。
     */
#if (SWDS_PORT_ENABLE_MASK & (1U << 1)) != 0U
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO, ENABLE);
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_JTAGDisable, ENABLE);
#endif

    for (uint8_t i = 0; i < SWDS_PORT_COUNT; i++) {
        SwdsPort_DoneGpioInit(&SwdsPort_Config[i]);
    }

    s_active_port = 0xFF;
    SwdsPort_OffAll();
}
