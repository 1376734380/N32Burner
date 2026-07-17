/**
 * @file SwdsPort_Bitbang.h
 * @brief Multi-port SWD GPIO lockstep primitives (L0).
 *
 * Drive the same SWCLK/SWDIO write waveform on several ports in one wall-clock
 * bit time. ACK/data sampling is per-port. Reads stay single-port elsewhere.
 *
 * First release: only single-line SWDIO ports (Port1~4). Port0 (dual-line) is
 * excluded by SwdsPort_MultiWriteEligibleMask().
 */
#ifndef __SWDSPORT_BITBANG_H__
#define __SWDSPORT_BITBANG_H__

#include "DAP_config.h"
#include "SwdsPort.h"

#ifndef BURNER_SWD_MULTI_WRITE_ENABLE
#define BURNER_SWD_MULTI_WRITE_ENABLE 1
#endif

/**
 * @brief Keep only enabled, single-line ports in mask (eligible for lockstep write).
 */
__STATIC_FORCEINLINE uint8_t SwdsPort_MultiWriteEligibleMask(uint8_t port_mask) {
    uint8_t out = 0U;
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        const SwdsPortPin_t *cfg;

        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        cfg = &SwdsPort_Config[p];
        if ((cfg->swdio_o_port == cfg->swdio_i_port) &&
            (cfg->swdio_o_pin == cfg->swdio_i_pin)) {
            out |= (uint8_t) (1U << p);
        }
    }
    return out;
}

__STATIC_FORCEINLINE uint8_t SwdsPort_MaskPopcount(uint8_t port_mask) {
    uint8_t n = 0U;
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        if (((port_mask >> p) & 1U) != 0U) {
            n++;
        }
    }
    return n;
}

__STATIC_FORCEINLINE void SwdsPort_MaskSwdioOut(uint8_t port_mask, uint32_t bit) {
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        const SwdsPortPin_t *cfg;

        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        cfg = &SwdsPort_Config[p];
        if ((bit & 1U) != 0U) {
            cfg->swdio_o_port->BSRR = cfg->swdio_o_pin;
        } else {
            cfg->swdio_o_port->BRR = cfg->swdio_o_pin;
        }
    }
}

__STATIC_FORCEINLINE void SwdsPort_MaskSwclkLow(uint8_t port_mask) {
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        SwdsPort_Config[p].swclk_port->BRR = SwdsPort_Config[p].swclk_pin;
    }
}

__STATIC_FORCEINLINE void SwdsPort_MaskSwclkHigh(uint8_t port_mask) {
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        SwdsPort_Config[p].swclk_port->BSRR = SwdsPort_Config[p].swclk_pin;
    }
}

/** Sample one SWDIO bit from each port in mask into bits_out[port]=0/1. */
__STATIC_FORCEINLINE void SwdsPort_MaskSwdioIn(uint8_t port_mask, uint8_t *bits_out) {
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        const SwdsPortPin_t *cfg;

        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        cfg = &SwdsPort_Config[p];
        bits_out[p] = (cfg->swdio_i_port->IDR & cfg->swdio_i_pin) ? 1U : 0U;
    }
}

__STATIC_FORCEINLINE void SwdsPort_MaskSwdioOutEnable(uint8_t port_mask) {
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        const SwdsPortPin_t *cfg;

        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        cfg = &SwdsPort_Config[p];
        /* Eligible mask is single-line only. */
        DAP_GPIO_SetMode(cfg->swdio_o_port, cfg->swdio_o_bit, DAP_GPIO_MODE_OUT);
    }
}

__STATIC_FORCEINLINE void SwdsPort_MaskSwdioOutDisable(uint8_t port_mask) {
    uint8_t p;

    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        const SwdsPortPin_t *cfg;

        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        cfg = &SwdsPort_Config[p];
        DAP_GPIO_SetMode(cfg->swdio_i_port, cfg->swdio_i_bit, DAP_GPIO_MODE_IN);
    }
}

/**
 * Ensure SWD GPIO is set up on every port in mask without turning siblings off.
 */
__STATIC_FORCEINLINE void SwdsPort_MaskSetupSwd(uint8_t port_mask) {
    SwdsPort_SetupMask(port_mask);
}

#endif /* __SWDSPORT_BITBANG_H__ */
