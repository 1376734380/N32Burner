/**
 * @file SW_DP_multi.c
 * @brief Lockstep multi-port SWD write transfer (L1).
 *
 * Write path only: same Request + Data on all ports in port_mask, per-port ACK.
 * Does not skip ACK. On mixed ACK / FAULT, completes data phase if any port OK
 * (to satisfy those targets), then returns non-OK aggregate status.
 */

#include "DAP_config.h"
#include "DAP.h"
#include "SwdsPort_Bitbang.h"

#if (DAP_SWD != 0)

#define SWD_MULTI_TRN 1U

static void swd_multi_write_bit(uint8_t port_mask, uint32_t bit) {
    SwdsPort_MaskSwdioOut(port_mask, bit);
    SwdsPort_MaskSwclkLow(port_mask);
    PIN_DELAY_FAST();
    SwdsPort_MaskSwclkHigh(port_mask);
    PIN_DELAY_FAST();
}

static void swd_multi_clock(uint8_t port_mask) {
    SwdsPort_MaskSwclkLow(port_mask);
    PIN_DELAY_FAST();
    SwdsPort_MaskSwclkHigh(port_mask);
    PIN_DELAY_FAST();
}

static void swd_multi_read_bit(uint8_t port_mask, uint8_t *bits_out) {
    SwdsPort_MaskSwclkLow(port_mask);
    PIN_DELAY_FAST();
    SwdsPort_MaskSwdioIn(port_mask, bits_out);
    SwdsPort_MaskSwclkHigh(port_mask);
    PIN_DELAY_FAST();
}

/**
 * @brief Lockstep SWD write transfer on multiple ports.
 * @param port_mask   Bit N = PortN (should already be MultiWriteEligible).
 * @param request     SWD request (RnW must be 0 / write).
 * @param data        32-bit write data (host little-endian word).
 * @param ack_per_port Output ACK[2:0] per port index; unused ports left unchanged.
 * @return DAP_TRANSFER_OK if all ports ACK OK; otherwise first non-OK ACK seen
 *         (WAIT preferred over FAULT for return value), or DAP_TRANSFER_ERROR.
 */
uint8_t SWD_TransferWriteMulti(uint8_t port_mask, uint32_t request, uint32_t data,
                               uint8_t ack_per_port[SWDS_PORT_COUNT]) {
    uint32_t parity;
    uint32_t bit;
    uint32_t n;
    uint32_t val;
    uint8_t  sample[SWDS_PORT_COUNT];
    uint8_t  p;
    uint8_t  all_ok   = 1U;
    uint8_t  all_wait = 1U;
    uint8_t  any_ok   = 0U;
    uint8_t  ret_ack  = DAP_TRANSFER_OK;
    uint8_t  saw_port = 0U;

    //如果没有口参与SWD操作或者请求带读位(RnW)
    if ((port_mask == 0U) || ((request & DAP_TRANSFER_RnW) != 0U)) {
        return (uint8_t) DAP_TRANSFER_ERROR;
    }

    port_mask = SwdsPort_MultiWriteEligibleMask(port_mask);
    if (port_mask == 0U) {
        return (uint8_t) DAP_TRANSFER_ERROR;
    }

    /* Packet Request */
    //SWD口处于输出模式，广播SWD通信请求
    parity = 0U;
    swd_multi_write_bit(port_mask, 1U);
    bit = request >> 0;
    swd_multi_write_bit(port_mask, bit);
    parity += bit;
    bit = request >> 1;
    swd_multi_write_bit(port_mask, bit);
    parity += bit;
    bit = request >> 2;
    swd_multi_write_bit(port_mask, bit);
    parity += bit;
    bit = request >> 3;
    swd_multi_write_bit(port_mask, bit);
    parity += bit;
    swd_multi_write_bit(port_mask, parity);
    swd_multi_write_bit(port_mask, 0U);
    swd_multi_write_bit(port_mask, 1U);// Park Bit，必须为 1

    /* Turnaround -> input */
    //SWD口转为输入模式，准备获取ACK
    SwdsPort_MaskSwdioOutDisable(port_mask);
    for (n = SWD_MULTI_TRN; n; n--) {
        swd_multi_clock(port_mask);
    }

    /* ACK[2:0] per port */
    //获取每个口的ACK，长度为3位
    for (n = 0U; n < 3U; n++) {
        swd_multi_read_bit(port_mask, sample);
        for (p = 0U; p < SWDS_PORT_COUNT; p++) {
            if (((port_mask >> p) & 1U) == 0U) {
                continue;
            }
            if (n == 0U) {
                ack_per_port[p] = (uint8_t) (sample[p] << 0);
            } else {
                ack_per_port[p] |= (uint8_t) (sample[p] << n);
            }
        }
    }

    //根据所有参与口的状态更新相应标志位
    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        uint8_t ack;

        if (((port_mask >> p) & 1U) == 0U) {
            continue;
        }
        saw_port = 1U;
        ack      = ack_per_port[p];
        if (ack != DAP_TRANSFER_OK) {//只要有一口不OK，那all_ok置0
            all_ok = 0U;
        } else {//只要有一口OK，那any_ok置1
            any_ok = 1U;
        }
        if (ack != DAP_TRANSFER_WAIT) {//只要有一口不在wait，那all_wait置0
            all_wait = 0U;
        }
        if ((ack != DAP_TRANSFER_OK) && (ret_ack == DAP_TRANSFER_OK)) {//将第一个非OK的ACK记录为ret_ack
            ret_ack = ack;
        }
    }

    //如果没有任何有效口，就恢复SWDIO的输出，并返回错误
    if (saw_port == 0U) {
        SwdsPort_MaskSwdioOutEnable(port_mask);
        SwdsPort_MaskSwdioOut(port_mask, 1U);
        return (uint8_t) DAP_TRANSFER_ERROR;
    }

    //如果所有参与口都OK
    if (all_ok != 0U) {
        /* Turnaround -> output, write data */
        //等待SWD_MULTI_TRN个时钟周期，等待另一方释放SWDIO
        for (n = SWD_MULTI_TRN; n; n--) {
            swd_multi_clock(port_mask);
        }
        //SWD口切回输出
        SwdsPort_MaskSwdioOutEnable(port_mask);
        val    = data;
        parity = 0U;
        for (n = 32U; n; n--) {//发32位数据
            swd_multi_write_bit(port_mask, val);
            parity += val;
            val >>= 1;
        }
        swd_multi_write_bit(port_mask, parity);//写1位校验(32个数据位之和mod2，不是CRC校验)
        SwdsPort_MaskSwdioOut(port_mask, 1U);//SWDIO发出数值为1的Park位，以满足SWD规定，供另一方接收
        return DAP_TRANSFER_OK;
    }

    if (all_wait != 0U) {//所有口都参与WAIT
        for (n = SWD_MULTI_TRN; n; n--) {
            swd_multi_clock(port_mask);
        }
        //SWDIO切换输出
        SwdsPort_MaskSwdioOutEnable(port_mask);
        SwdsPort_MaskSwdioOut(port_mask, 1U);
        return DAP_TRANSFER_WAIT;
    }

    /* Mixed / FAULT: if any OK, still clock data so those targets complete. */
    //如果有的口OK，有的口又出错
    if (any_ok != 0U) {
        for (n = SWD_MULTI_TRN; n; n--) {
            swd_multi_clock(port_mask);
        }
        //SWDIO切换至输出
        SwdsPort_MaskSwdioOutEnable(port_mask);
        val    = data;
        parity = 0U;
        for (n = 32U; n; n--) {//写32位数据
            swd_multi_write_bit(port_mask, val);
            parity += val;
            val >>= 1;
        }
        //写1位校验
        swd_multi_write_bit(port_mask, parity);
    } else {//如果没有一个口是OK的
        for (n = SWD_MULTI_TRN; n; n--) {
            swd_multi_clock(port_mask);
        }
        //SWDIO恢复输出
        SwdsPort_MaskSwdioOutEnable(port_mask);
    }
    SwdsPort_MaskSwdioOut(port_mask, 1U);

    if ((ret_ack == DAP_TRANSFER_OK) || (ret_ack == 0U)) {//如果ret_ack仍是OK或0
        ret_ack = (uint8_t) DAP_TRANSFER_ERROR;
    }
    return ret_ack;
}

#endif /* DAP_SWD */
