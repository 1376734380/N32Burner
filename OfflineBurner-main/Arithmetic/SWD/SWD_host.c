/**
 * @file    SWDd_host.c
 * @brief   Host driver for accessing the DAP
 */

#include "swd_host.h"
#include "DAP.h"
#include "DAP_config.h"
#include "SwdsPort.h"
#include "SwdsPort_Bitbang.h"
#include "debug_cm.h"

#define NVIC_Addr (0xe000e000)
#define DBG_Addr  (0xe000edf0)

// AP CSW register, base value
#define CSW_VALUE (CSW_RESERVED | CSW_MSTRDBG | CSW_HPROT | CSW_DBGSTAT | CSW_SADDRINC)

// SWD register access
#define SWD_REG_AP     (1)
#define SWD_REG_DP     (0)
#define SWD_REG_R      (1 << 1)
#define SWD_REG_W      (0 << 1)
#define SWD_REG_ADR(a) (a & 0x0c)

#define DCRDR  0xE000EDF8
#define DCRSR  0xE000EDF4
#define DHCSR  0xE000EDF0
#define REGWnR (1 << 16)

#define MAX_SWD_RETRY 10
#define MAX_TIMEOUT   1000000   // Timeout for syscalls on target
#define SWD_HALT_WAIT_MAX 10000U  // reset/halt 握手等待上限（避免单线口空转百万次）

/*
 * A-1: 块写快路径。缓存活动端口寄存器到局部变量，紧凑内联连续写 DRW，
 *      去除每-bit 的 g_swd_active 间接寻址与 swd_transfer_retry→SWD_Transfer→
 *      SWD_TransferFast 函数调用链开销。仅在 DAP_Data.fast_clock 时启用。
 *   SWD_FAST_BLOCK_WRITE   : 1=启用快写；0=回退原逐字 swd_transfer_retry。
 *   SWD_FAST_BLOCK_EDGE_NOP: 每个时钟沿额外延时迭代数（0=最快）。若去除开销后
 *      实际 SWCLK 偏高导致目标 SWD 报错/校验失败，逐步加大此值降速。
 */
#ifndef SWD_FAST_BLOCK_WRITE
#define SWD_FAST_BLOCK_WRITE 1
#endif
#ifndef SWD_FAST_BLOCK_EDGE_NOP
#define SWD_FAST_BLOCK_EDGE_NOP 0U
#endif

// #define SCB_AIRCR_PRIGROUP_Pos              8
// #define SCB_AIRCR_PRIGROUP_Msk             (7UL << SCB_AIRCR_PRIGROUP_Pos)

static DAP_STATE dap_state;

static DAP_STATE s_dap_port_cache[SWD_DAP_PORT_MAX];
static uint8_t   s_dap_port_valid[SWD_DAP_PORT_MAX];

swd_multi_stats_t swd_multi_stats;

void swd_multi_stats_reset(void) {
    swd_multi_stats.hit_bytes    = 0U;
    swd_multi_stats.fallback_cnt = 0U;
}

/**
 * @brief  延时函数
 * @note
 * @param  ms: 延时的毫秒数
 * @retval None
 */
void delaymS(uint32_t ms) {
    uint32_t cnt = SystemCoreClock / 4 / 1000 * ms;

    for (uint32_t i = 0; i < cnt; i++) {
        __NOP();
    }
}

/**
 * @brief  将32位整数转换为字节数组
 * @note   按小端格式转换
 * @param  res: 输出的字节数组
 * @param  data: 要转换的32位数据
 * @param  len: 转换的字节长度
 * @retval None
 */
static void int2array(uint8_t* res, uint32_t data, uint8_t len) {
    uint8_t i = 0;

    for (i = 0; i < len; i++) {
        res[i] = (data >> 8 * i) & 0xFF;
    }
}

/**
 * @brief  SWD传输重试函数
 * @note   当传输返回等待状态时会重试
 * @param  req: SWD请求
 * @param  data: 传输数据指针
 * @retval 传输应答状态
 */
static uint8_t swd_transfer_retry(uint32_t req, uint32_t* data) {
    uint8_t i, ack;

    for (i = 0; i < MAX_SWD_RETRY; i++) {
        ack = SWD_Transfer(req, data);

        if (ack != DAP_TRANSFER_WAIT) {
            return ack;
        }
    }

    return ack;
}

/**
 * @brief  初始化SWD接口
 * @note   配置DAP和SWD端口
 * @param  None
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_init(void) {
    DAP_Setup();
    SwdsPort_ReapplySwdClock();
    PORT_SWD_SETUP();

    return 0;
}

/**
 * @brief  关闭SWD接口
 * @note   关闭端口电源
 * @param  None
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_off(void) {
    PORT_OFF();

    return 0;
}

/**
 * @brief  读取调试端口寄存器
 * @note   读取DP寄存器的值
 * @param  adr: 寄存器地址
 * @param  val: 读取到的值
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_read_dp(uint8_t adr, uint32_t* val) {
    uint32_t tmp_in;
    uint8_t  tmp_out[4];
    uint8_t  ack;
    uint32_t tmp;

    tmp_in = SWD_REG_DP | SWD_REG_R | SWD_REG_ADR(adr);
    ack    = swd_transfer_retry(tmp_in, (uint32_t*) tmp_out);

    *val = 0;
    tmp  = tmp_out[3];
    *val |= (tmp << 24);
    tmp = tmp_out[2];
    *val |= (tmp << 16);
    tmp = tmp_out[1];
    *val |= (tmp << 8);
    tmp = tmp_out[0];
    *val |= (tmp << 0);

    return (ack == 0x01) ? 0 : -1;
}

/**
 * @brief  写入调试端口寄存器
 * @note   写入DP寄存器的值
 * @param  adr: 寄存器地址
 * @param  val: 要写入的值
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_write_dp(uint8_t adr, uint32_t val) {
    uint32_t req;
    uint8_t  data[4];
    uint8_t  ack;

    switch (adr) {
        case DP_SELECT:
            if (dap_state.select == val) {
                return 0;
            }

            dap_state.select = val;
            break;

        default:
            break;
    }

    req = SWD_REG_DP | SWD_REG_W | SWD_REG_ADR(adr);
    int2array(data, val, 4);
    ack = swd_transfer_retry(req, (uint32_t*) data);

    return (ack == 0x01) ? 0 : -1;
}

/**
 * @brief  读取访问端口寄存器
 * @note   读取AP寄存器的值
 * @param  adr: 寄存器地址
 * @param  val: 读取到的值
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_read_ap(uint32_t adr, uint32_t* val) {
    uint8_t  tmp_in, ack;
    uint8_t  tmp_out[4];
    uint32_t tmp;
    uint32_t apsel    = adr & 0xff000000;
    uint32_t bank_sel = adr & APBANKSEL;

    if (swd_write_dp(DP_SELECT, apsel | bank_sel) != 0) {
        return -1;
    }

    tmp_in = SWD_REG_AP | SWD_REG_R | SWD_REG_ADR(adr);
    // first dummy read
    swd_transfer_retry(tmp_in, (uint32_t*) tmp_out);
    ack = swd_transfer_retry(tmp_in, (uint32_t*) tmp_out);

    *val = 0;
    tmp  = tmp_out[3];
    *val |= (tmp << 24);
    tmp = tmp_out[2];
    *val |= (tmp << 16);
    tmp = tmp_out[1];
    *val |= (tmp << 8);
    tmp = tmp_out[0];
    *val |= (tmp << 0);

    return (ack == 0x01) ? 0 : -1;
}

/**
 * @brief  写入访问端口寄存器
 * @note   写入AP寄存器的值
 * @param  adr: 寄存器地址
 * @param  val: 要写入的值
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_write_ap(uint32_t adr, uint32_t val) {
    uint8_t  data[4];
    uint8_t  req, ack;
    uint32_t apsel    = adr & 0xff000000;
    uint32_t bank_sel = adr & APBANKSEL;

    if (swd_write_dp(DP_SELECT, apsel | bank_sel) != 0) {
        return -1;
    }

    switch (adr) {
        case AP_CSW:
            if (dap_state.csw == val) {
                return 0;
            }

            dap_state.csw = val;
            break;

        default:
            break;
    }

    req = SWD_REG_AP | SWD_REG_W | SWD_REG_ADR(adr);
    int2array(data, val, 4);

    if (swd_transfer_retry(req, (uint32_t*) data) != 0x01) {
        return -1;
    }

    req = SWD_REG_DP | SWD_REG_R | SWD_REG_ADR(DP_RDBUFF);
    ack = swd_transfer_retry(req, NULL);

    return (ack == 0x01) ? 0 : -1;
}

#if SWD_FAST_BLOCK_WRITE
#if (SWD_FAST_BLOCK_EDGE_NOP > 0U)
#define FB_DLY()                                                  \
    do {                                                          \
        volatile uint32_t _d = (SWD_FAST_BLOCK_EDGE_NOP);         \
        while (_d--) { __NOP(); }                                 \
    } while (0)
#else
#define FB_DLY() do { } while (0)
#endif

/*
 * A-1: 连续写 size_in_words 个 32 位字到 DRW（地址自增模式，TAR/CSW 由调用方设好）。
 *      忠实复刻 SWD_TransferFast 的「AP 写」事务 + swd_transfer_retry 的 WAIT 重试，
 *      但所有引脚寄存器/掩码预载入局部变量，去掉热路径上的全局结构反复解引用与函数调用。
 *      假定 data_phase=0（本工程默认值，见 DAP.c DAP_Setup）。
 */
static int8_t swd_drw_write_burst_fast(const uint8_t *data, uint32_t words) {
    GPIO_TypeDef *clk    = g_swd_active.swclk_port;
    uint32_t      clkp   = g_swd_active.swclk_pin;
    GPIO_TypeDef *dout   = g_swd_active.swdio_o_port;
    uint32_t      doutp  = g_swd_active.swdio_o_pin;
    GPIO_TypeDef *din    = g_swd_active.swdio_i_port;
    uint32_t      dinp   = g_swd_active.swdio_i_pin;
    uint8_t       single = DAP_SWDIO_SINGLE_PIN();
    uint8_t       so_bit = g_swd_active.swdio_o_bit;
    uint8_t       si_bit = g_swd_active.swdio_i_bit;
    /* 本工程 DAP_Setup 固定 turnaround=1、idle_cycles=0、data_phase=0，不经 USB DAP
     * 命令改写；直接取默认常量，避免依赖被 #if(DAP_SWD) 包裹的 swd_conf 字段
     * （SWD_host.c 中 DAP.h 早于 DAP_config.h 包含，该 TU 结构体内无 swd_conf）。*/
    uint32_t      trn    = 1U;
    uint32_t      idle   = 0U;
    const uint32_t req   = (uint32_t)(SWD_REG_AP | SWD_REG_W | (3 << 2)); /* DRW 写 */
    uint32_t      w;

/* 写一位：先驱动 SWDIO，再 SWCLK 下降->上升（与 SW_WRITE_BIT 等价）*/
#define FB_WR(b)                                              \
    do {                                                      \
        if ((b) & 1U) { dout->BSRR = doutp; }                 \
        else          { dout->BRR  = doutp; }                 \
        clk->BRR = clkp;  FB_DLY();                           \
        clk->BSRR = clkp; FB_DLY();                           \
    } while (0)
/* 读一位：SWCLK 下降->采样->上升 */
#define FB_RD(v)                                              \
    do {                                                      \
        clk->BRR = clkp; FB_DLY();                            \
        (v) = (din->IDR & dinp) ? 1U : 0U;                    \
        clk->BSRR = clkp; FB_DLY();                           \
    } while (0)
/* 空跳一个时钟（turnaround / idle） */
#define FB_CYC()                                              \
    do {                                                      \
        clk->BRR = clkp; FB_DLY();                            \
        clk->BSRR = clkp; FB_DLY();                           \
    } while (0)
/* 方向切换：单线口需重配 SWDIO 模式寄存器；双线口输入由独立脚承担 */
#define FB_OUT_DIS()                                          \
    do {                                                      \
        if (single) { DAP_GPIO_SetMode(din, si_bit, DAP_GPIO_MODE_IN); } \
        else        { dout->BSRR = doutp; }                   \
    } while (0)
#define FB_OUT_EN()                                           \
    do {                                                      \
        if (single) { DAP_GPIO_SetMode(dout, so_bit, DAP_GPIO_MODE_OUT); } \
    } while (0)

    for (w = 0; w < words; w++) {
        uint32_t val = (uint32_t)data[0] |
                       ((uint32_t)data[1] << 8) |
                       ((uint32_t)data[2] << 16) |
                       ((uint32_t)data[3] << 24);
        uint32_t retry;
        uint8_t  done = 0U;

        data += 4;

        for (retry = 0; retry < MAX_SWD_RETRY; retry++) {
            uint32_t parity = 0U;
            uint32_t bit;
            uint32_t ack;
            uint32_t n;
            uint32_t v;

            /* Packet Request */
            FB_WR(1U);                            /* Start */
            bit = req >> 0; FB_WR(bit); parity += bit;   /* APnDP */
            bit = req >> 1; FB_WR(bit); parity += bit;   /* RnW   */
            bit = req >> 2; FB_WR(bit); parity += bit;   /* A2    */
            bit = req >> 3; FB_WR(bit); parity += bit;   /* A3    */
            FB_WR(parity);                        /* Parity */
            FB_WR(0U);                            /* Stop  */
            FB_WR(1U);                            /* Park  */

            /* Turnaround -> 输入 */
            FB_OUT_DIS();
            for (n = trn; n; n--) { FB_CYC(); }

            /* ACK */
            FB_RD(bit); ack  = bit << 0;
            FB_RD(bit); ack |= bit << 1;
            FB_RD(bit); ack |= bit << 2;

            if (ack == DAP_TRANSFER_OK) {
                /* Turnaround -> 输出 */
                for (n = trn; n; n--) { FB_CYC(); }
                FB_OUT_EN();
                /* 写 32 位数据 + 校验位 */
                v = val; parity = 0U;
                for (n = 32U; n; n--) { FB_WR(v); parity += v; v >>= 1; }
                FB_WR(parity);
                /* Idle cycles */
                if (idle) {
                    dout->BRR = doutp;
                    for (n = idle; n; n--) { FB_CYC(); }
                }
                dout->BSRR = doutp;
                done = 1U;
                break;
            }

            if ((ack == DAP_TRANSFER_WAIT) || (ack == DAP_TRANSFER_FAULT)) {
                /* data_phase=0：直接 turnaround 回输出 */
                for (n = trn; n; n--) { FB_CYC(); }
                FB_OUT_EN();
                dout->BSRR = doutp;
                if (ack == DAP_TRANSFER_FAULT) {
                    return -1;
                }
                continue;   /* WAIT：整字重试 */
            }

            /* 协议错误：退避 */
            for (n = trn + 32U + 1U; n; n--) { FB_CYC(); }
            FB_OUT_EN();
            dout->BSRR = doutp;
            return -1;
        }

        if (done == 0U) {
            return -1;   /* WAIT 重试用尽 */
        }
    }

    return 0;
}

/*
 * A-1R: 连续从 DRW 读 words 个 32 位字（地址自增；CSW/TAR 与首个 dummy 读由调用方设好，
 *       最后一字由调用方读 DP_RDBUFF）。忠实复刻 SWD_TransferFast 的「AP 读」事务 +
 *       swd_transfer_retry 的 WAIT 重试 + 奇偶校验，引脚寄存器/掩码预载入局部变量。
 *       假定 data_phase=0。校验位错误按协议视为失败返回 -1。
 */
static int8_t swd_drw_read_burst_fast(uint8_t *data, uint32_t words) {
    GPIO_TypeDef *clk    = g_swd_active.swclk_port;
    uint32_t      clkp   = g_swd_active.swclk_pin;
    GPIO_TypeDef *dout   = g_swd_active.swdio_o_port;
    uint32_t      doutp  = g_swd_active.swdio_o_pin;
    GPIO_TypeDef *din    = g_swd_active.swdio_i_port;
    uint32_t      dinp   = g_swd_active.swdio_i_pin;
    uint8_t       single = DAP_SWDIO_SINGLE_PIN();
    uint8_t       so_bit = g_swd_active.swdio_o_bit;
    uint8_t       si_bit = g_swd_active.swdio_i_bit;
    uint32_t      trn    = 1U;
    uint32_t      idle   = 0U;
    const uint32_t req   = (uint32_t)(SWD_REG_AP | SWD_REG_R | AP_DRW); /* DRW 读 */
    uint32_t      w;

    for (w = 0; w < words; w++) {
        uint32_t retry;
        uint8_t  done = 0U;

        for (retry = 0; retry < MAX_SWD_RETRY; retry++) {
            uint32_t parity = 0U;
            uint32_t bit;
            uint32_t ack;
            uint32_t n;
            uint32_t val;

            /* Packet Request */
            FB_WR(1U);                            /* Start */
            bit = req >> 0; FB_WR(bit); parity += bit;   /* APnDP */
            bit = req >> 1; FB_WR(bit); parity += bit;   /* RnW   */
            bit = req >> 2; FB_WR(bit); parity += bit;   /* A2    */
            bit = req >> 3; FB_WR(bit); parity += bit;   /* A3    */
            FB_WR(parity);                        /* Parity */
            FB_WR(0U);                            /* Stop  */
            FB_WR(1U);                            /* Park  */

            /* Turnaround -> 输入 */
            FB_OUT_DIS();
            for (n = trn; n; n--) { FB_CYC(); }

            /* ACK */
            FB_RD(bit); ack  = bit << 0;
            FB_RD(bit); ack |= bit << 1;
            FB_RD(bit); ack |= bit << 2;

            if (ack == DAP_TRANSFER_OK) {
                /* 读 32 位数据 + 校验位 */
                val = 0U; parity = 0U;
                for (n = 32U; n; n--) {
                    FB_RD(bit);
                    parity += bit;
                    val >>= 1;
                    val  |= bit << 31;
                }
                FB_RD(bit);   /* 校验位 */
                /* Turnaround -> 输出 */
                for (n = trn; n; n--) { FB_CYC(); }
                FB_OUT_EN();
                /* Idle cycles */
                if (idle) {
                    dout->BRR = doutp;
                    for (n = idle; n; n--) { FB_CYC(); }
                }
                dout->BSRR = doutp;

                if (((parity ^ bit) & 1U) != 0U) {
                    return -1;   /* 奇偶校验失败 */
                }
                data[0] = (uint8_t)(val);
                data[1] = (uint8_t)(val >> 8);
                data[2] = (uint8_t)(val >> 16);
                data[3] = (uint8_t)(val >> 24);
                data += 4;
                done = 1U;
                break;
            }

            if ((ack == DAP_TRANSFER_WAIT) || (ack == DAP_TRANSFER_FAULT)) {
                /* data_phase=0：直接 turnaround 回输出 */
                for (n = trn; n; n--) { FB_CYC(); }
                FB_OUT_EN();
                dout->BSRR = doutp;
                if (ack == DAP_TRANSFER_FAULT) {
                    return -1;
                }
                continue;   /* WAIT：整字重试 */
            }

            /* 协议错误：退避 */
            for (n = trn + 32U + 1U; n; n--) { FB_CYC(); }
            FB_OUT_EN();
            dout->BSRR = doutp;
            return -1;
        }

        if (done == 0U) {
            return -1;   /* WAIT 重试用尽 */
        }
    }

    return 0;
}

#undef FB_WR
#undef FB_RD
#undef FB_CYC
#undef FB_OUT_DIS
#undef FB_OUT_EN
#undef FB_DLY
#endif /* SWD_FAST_BLOCK_WRITE */

/**
 * @brief  写入32位字对齐数据块到目标内存
 * @note   使用地址自增模式，大小以字节为单位
 * @param  address: 目标地址
 * @param  data: 数据指针
 * @param  size: 数据大小（字节）
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_write_block(uint32_t address, uint8_t* data, uint32_t size) {
    uint8_t  tmp_in[4], req;
    uint32_t size_in_words;
    uint32_t i, ack;

    if (size == 0) {
        return -1;
    }

    size_in_words = size / 4;

    // CSW register
    if (swd_write_ap(AP_CSW, CSW_VALUE | CSW_SIZE32) != 0) {
        return -1;
    }

    // TAR write
    req = SWD_REG_AP | SWD_REG_W | (1 << 2);
    int2array(tmp_in, address, 4);

    if (swd_transfer_retry(req, (uint32_t*) tmp_in) != 0x01) {
        return -1;
    }

    // DRW write
#if SWD_FAST_BLOCK_WRITE
    if (DAP_Data.fast_clock) {
        if (swd_drw_write_burst_fast(data, size_in_words) != 0) {
            return -1;
        }
        data += size_in_words * 4U;
    } else
#endif
    {
        req = SWD_REG_AP | SWD_REG_W | (3 << 2);

        for (i = 0; i < size_in_words; i++) {
            if (swd_transfer_retry(req, (uint32_t*) data) != 0x01) {
                return -1;
            }

            data += 4;
        }
    }

    // dummy read
    req = SWD_REG_DP | SWD_REG_R | SWD_REG_ADR(DP_RDBUFF);
    ack = swd_transfer_retry(req, NULL);
    return (ack == 0x01) ? 0 : -1;
}

/**
 * @brief  从目标内存读取32位字对齐数据块
 * @note   使用地址自增模式，大小以字节为单位
 * @param  address: 目标地址
 * @param  data: 数据缓冲区指针
 * @param  size: 数据大小（字节）
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_read_block(uint32_t address, uint8_t* data, uint32_t size) {
    uint8_t  tmp_in[4], req, ack;
    uint32_t size_in_words;
    uint32_t i;

    if (size == 0) {
        return -1;
    }

    size_in_words = size / 4;

    if (swd_write_ap(AP_CSW, CSW_VALUE | CSW_SIZE32) != 0) {
        return -1;
    }

    // TAR write
    req = SWD_REG_AP | SWD_REG_W | AP_TAR;
    int2array(tmp_in, address, 4);

    if (swd_transfer_retry(req, (uint32_t*) tmp_in) != DAP_TRANSFER_OK) {
        return -1;
    }

    // read data
    req = SWD_REG_AP | SWD_REG_R | AP_DRW;

    // initiate first read, data comes back in next read
    if (swd_transfer_retry(req, NULL) != 0x01) {
        return -1;
    }

#if SWD_FAST_BLOCK_WRITE
    if (DAP_Data.fast_clock) {
        if (swd_drw_read_burst_fast(data, size_in_words - 1U) != 0) {
            return -1;
        }
        data += (size_in_words - 1U) * 4U;
    } else
#endif
    {
        for (i = 0; i < (size_in_words - 1); i++) {
            if (swd_transfer_retry(req, (uint32_t*) data) != DAP_TRANSFER_OK) {
                return -1;
            }

            data += 4;
        }
    }

    // read last word
    req = SWD_REG_DP | SWD_REG_R | SWD_REG_ADR(DP_RDBUFF);
    ack = swd_transfer_retry(req, (uint32_t*) data);
    return (ack == 0x01) ? 0 : -1;
}

/**
 * @brief  读取目标内存数据
 * @note   读取单个32位字数据
 * @param  addr: 目标地址
 * @param  val: 读取到的值
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_read_data(uint32_t addr, uint32_t* val) {
    uint8_t  tmp_in[4];
    uint8_t  tmp_out[4];
    uint8_t  req, ack;
    uint32_t tmp;
    // put addr in TAR register
    int2array(tmp_in, addr, 4);
    req = SWD_REG_AP | SWD_REG_W | (1 << 2);

    if (swd_transfer_retry(req, (uint32_t*) tmp_in) != 0x01) {
        return -1;
    }

    // read data
    req = SWD_REG_AP | SWD_REG_R | (3 << 2);

    if (swd_transfer_retry(req, (uint32_t*) tmp_out) != 0x01) {
        return -1;
    }

    // dummy read
    req  = SWD_REG_DP | SWD_REG_R | SWD_REG_ADR(DP_RDBUFF);
    ack  = swd_transfer_retry(req, (uint32_t*) tmp_out);
    *val = 0;
    tmp  = tmp_out[3];
    *val |= (tmp << 24);
    tmp = tmp_out[2];
    *val |= (tmp << 16);
    tmp = tmp_out[1];
    *val |= (tmp << 8);
    tmp = tmp_out[0];
    *val |= (tmp << 0);
    return (ack == 0x01) ? 0 : -1;
}

/**
 * @brief  写入目标内存数据
 * @note   写入单个32位字数据
 * @param  address: 目标地址
 * @param  data: 要写入的数据
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_write_data(uint32_t address, uint32_t data) {
    uint8_t tmp_in[4];
    uint8_t req, ack;
    // put addr in TAR register
    int2array(tmp_in, address, 4);
    req = SWD_REG_AP | SWD_REG_W | (1 << 2);

    if (swd_transfer_retry(req, (uint32_t*) tmp_in) != 0x01) {
        return -1;
    }

    // write data
    int2array(tmp_in, data, 4);
    req = SWD_REG_AP | SWD_REG_W | (3 << 2);

    if (swd_transfer_retry(req, (uint32_t*) tmp_in) != 0x01) {
        return -1;
    }

    // dummy read
    req = SWD_REG_DP | SWD_REG_R | SWD_REG_ADR(DP_RDBUFF);
    ack = swd_transfer_retry(req, NULL);
    return (ack == 0x01) ? 0 : -1;
}

/**
 * @brief  从目标内存读取32位字
 * @note   读取单个32位字数据
 * @param  addr: 目标地址
 * @param  val: 读取到的值
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_read_word(uint32_t addr, uint32_t* val) {
    if (swd_write_ap(AP_CSW, CSW_VALUE | CSW_SIZE32) != 0) {
        return -1;
    }

    if (swd_read_data(addr, val) != 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief  向目标内存写入32位字
 * @note   写入单个32位字数据
 * @param  addr: 目标地址
 * @param  val: 要写入的值
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_write_word(uint32_t addr, uint32_t val) {
    if (swd_write_ap(AP_CSW, CSW_VALUE | CSW_SIZE32) != 0) {
        return -1;
    }

    if (swd_write_data(addr, val) != 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief  从目标内存读取8位字节
 * @note   读取单个8位字节数据
 * @param  addr: 目标地址
 * @param  val: 读取到的值
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_read_byte(uint32_t addr, uint8_t* val) {
    uint32_t tmp;

    if (swd_write_ap(AP_CSW, CSW_VALUE | CSW_SIZE8) != 0) {
        return -1;
    }

    if (swd_read_data(addr, &tmp) != 0) {
        return -1;
    }

    *val = (uint8_t) (tmp >> ((addr & 0x03) << 3));
    return 0;
}

/**
 * @brief  向目标内存写入8位字节
 * @note   写入单个8位字节数据
 * @param  addr: 目标地址
 * @param  val: 要写入的值
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_write_byte(uint32_t addr, uint8_t val) {
    uint32_t tmp;

    if (swd_write_ap(AP_CSW, CSW_VALUE | CSW_SIZE8) != 0) {
        return -1;
    }

    tmp = val << ((addr & 0x03) << 3);

    if (swd_write_data(addr, tmp) != 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief  从目标内存读取非对齐数据
 * @note   可读取任意地址和大小的数据，大小以字节为单位
 * @param  address: 目标地址
 * @param  data: 数据缓冲区指针
 * @param  size: 数据大小（字节）
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_read_memory(uint32_t address, uint8_t* data, uint32_t size) {
    uint32_t n;

    // Read bytes until word aligned
    while ((size > 0) && (address & 0x3)) {
        if (swd_read_byte(address, data) != 0) {
            return -1;
        }

        address++;
        data++;
        size--;
    }

    // Read word aligned blocks
    while (size > 3) {
        n = size & 0xFFFFFFFC;   // Only count complete words remaining

        if (swd_read_block(address, data, n) != 0) {
            return -1;
        }

        address += n;
        data += n;
        size -= n;
    }

    // Read remaining bytes
    while (size > 0) {
        if (swd_read_byte(address, data) != 0) {
            return -1;
        }

        address++;
        data++;
        size--;
    }

    return 0;
}

/**
 * @brief  向目标内存写入非对齐数据
 * @note   可写入任意地址和大小的数据，大小以字节为单位
 * @param  address: 目标地址
 * @param  data: 数据指针
 * @param  size: 数据大小（字节）
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_write_memory(uint32_t address, uint8_t* data, uint32_t size) {
    uint32_t n = 0;

    // Write bytes until word aligned
    while ((size > 0) && (address & 0x3)) {
        if (swd_write_byte(address, *data) != 0) {
            return -1;
        }

        address++;
        data++;
        size--;
    }

    // Write word aligned blocks
    while (size > 3) {
        n = size & 0xFFFFFFFC;   // Only count complete words remaining

        if (swd_write_block(address, data, n) != 0) {
            return -1;
        }

        address += n;
        data += n;
        size -= n;
    }

    // Write remaining bytes
    while (size > 0) {
        if (swd_write_byte(address, *data) != 0) {
            return -1;
        }

        address++;
        data++;
        size--;
    }

    return 0;
}

#if BURNER_SWD_MULTI_WRITE_ENABLE
/**
 * Lockstep DRW burst write on port_mask. CSW/TAR must already match on each port.
 * On failure sets *fail_mask_out to the attempted mask (caller falls back serially).
 */
static int8_t swd_drw_write_burst_fast_multi(uint8_t port_mask, const uint8_t *data,
                                             uint32_t words, uint8_t *fail_mask_out) {
    const uint32_t req = (uint32_t) (SWD_REG_AP | SWD_REG_W | (3 << 2));
    uint32_t       w;
    uint8_t        acks[SWDS_PORT_COUNT];

    if (fail_mask_out != NULL) {
        *fail_mask_out = 0U;
    }

    port_mask = SwdsPort_MultiWriteEligibleMask(port_mask);
    if ((port_mask == 0U) || (words == 0U) || (data == NULL)) {
        if (fail_mask_out != NULL) {
            *fail_mask_out = port_mask;
        }
        return -1;
    }

    SwdsPort_SetupMask(port_mask);

    for (w = 0U; w < words; w++) {
        uint32_t val = (uint32_t) data[0] | ((uint32_t) data[1] << 8) |
                       ((uint32_t) data[2] << 16) | ((uint32_t) data[3] << 24);
        uint32_t retry;
        uint8_t  done = 0U;

        data += 4;

        for (retry = 0U; retry < MAX_SWD_RETRY; retry++) {
            uint8_t ack = SWD_TransferWriteMulti(port_mask, req, val, acks);

            if (ack == DAP_TRANSFER_OK) {
                done = 1U;
                break;
            }
            if (ack == DAP_TRANSFER_WAIT) {
                continue;
            }
            /* Mixed / FAULT / error: abort multi; RAM may be partially written. */
            if (fail_mask_out != NULL) {
                *fail_mask_out = port_mask;
            }
            swd_multi_stats.fallback_cnt++;
            return -1;
        }

        if (done == 0U) {
            if (fail_mask_out != NULL) {
                *fail_mask_out = port_mask;
            }
            swd_multi_stats.fallback_cnt++;
            return -1;
        }
    }

    return 0;
}

/**
 * @brief Write the same buffer to the same address on multiple SWD ports (lockstep DRW).
 * @note  Serially aligns CSW/TAR per port, then lockstep-bursts DRW. On failure,
 *        *fail_mask_out names ports that need a serial swd_write_memory fallback.
 *        Dual-line Port0 is excluded from the multi mask.
 */
int8_t swd_write_memory_multi(uint8_t port_mask, uint32_t address, uint8_t *data, uint32_t size,
                              uint8_t *fail_mask_out) {
    uint8_t  eligible;
    uint8_t  p;
    uint8_t  fail = 0U;
    uint32_t size_in_words;
    uint8_t  tmp_in[4];
    uint8_t  req;
    uint8_t  ack;

    if (fail_mask_out != NULL) {
        *fail_mask_out = 0U;
    }

    if ((data == NULL) || (size == 0U) || ((size & 3U) != 0U) || ((address & 3U) != 0U)) {
        return -1;
    }

    eligible = SwdsPort_MultiWriteEligibleMask(port_mask);
    if (SwdsPort_MaskPopcount(eligible) < 2U) {
        /* Not worth lockstep — caller should use single-port path. */
        if (fail_mask_out != NULL) {
            *fail_mask_out = port_mask;
        }
        swd_multi_stats.fallback_cnt++;
        return -1;
    }

    size_in_words = size / 4U;

    /* Serial: set CSW + TAR on each port (DAP view must match before lockstep). */
    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        if (((eligible >> p) & 1U) == 0U) {
            continue;
        }
        SwdsPort_Select(p);
        if (swd_write_ap(AP_CSW, CSW_VALUE | CSW_SIZE32) != 0) {
            fail |= (uint8_t) (1U << p);
            continue;
        }
        req = SWD_REG_AP | SWD_REG_W | (1 << 2);
        int2array(tmp_in, address, 4);
        if (swd_transfer_retry(req, (uint32_t *) tmp_in) != 0x01) {
            fail |= (uint8_t) (1U << p);
        }
    }

    if (fail != 0U) {
        if (fail_mask_out != NULL) {
            *fail_mask_out = eligible; /* full eligible set: safest serial redo */
        }
        swd_multi_stats.fallback_cnt++;
        return -1;
    }

    if (swd_drw_write_burst_fast_multi(eligible, data, size_in_words, &fail) != 0) {
        if (fail_mask_out != NULL) {
            *fail_mask_out = (fail != 0U) ? fail : eligible;
        }
        return -1;
    }

    /* Serial dummy RDBUFF flush per port */
    for (p = 0U; p < SWDS_PORT_COUNT; p++) {
        if (((eligible >> p) & 1U) == 0U) {
            continue;
        }
        SwdsPort_Select(p);
        req = SWD_REG_DP | SWD_REG_R | SWD_REG_ADR(DP_RDBUFF);
        ack = swd_transfer_retry(req, NULL);
        if (ack != 0x01) {
            fail |= (uint8_t) (1U << p);
        }
        swd_dap_port_save(p);
    }

    if (fail != 0U) {
        if (fail_mask_out != NULL) {
            *fail_mask_out = eligible;
        }
        swd_multi_stats.fallback_cnt++;
        return -1;
    }

    swd_multi_stats.hit_bytes += size * (uint32_t) SwdsPort_MaskPopcount(eligible);
    return 0;
}
#else /* !BURNER_SWD_MULTI_WRITE_ENABLE */
int8_t swd_write_memory_multi(uint8_t port_mask, uint32_t address, uint8_t *data, uint32_t size,
                              uint8_t *fail_mask_out) {
    (void) address;
    (void) data;
    (void) size;
    if (fail_mask_out != NULL) {
        *fail_mask_out = port_mask;
    }
    swd_multi_stats.fallback_cnt++;
    return -1;
}
#endif /* BURNER_SWD_MULTI_WRITE_ENABLE */

/**
 * @brief  写入调试状态到目标核心
 * @note   设置核心寄存器状态用于系统调用执行
 * @param  state: 调试状态结构体指针
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_write_debug_state(DEBUG_STATE* state) {
    uint32_t i, status;

    if (swd_write_dp(DP_SELECT, 0) != 0) {
        return -1;
    }

    // R0, R1, R2, R3
    for (i = 0; i < 4; i++) {
        if (swd_write_core_register(i, state->r[i]) != 0) {
            return -1;
        }
    }

    // R9
    if (swd_write_core_register(9, state->r[9]) != 0) {
        return -1;
    }

    // R13, R14, R15
    for (i = 13; i < 16; i++) {
        if (swd_write_core_register(i, state->r[i]) != 0) {
            return -1;
        }
    }

    // xPSR
    if (swd_write_core_register(16, state->xpsr) != 0) {
        return -1;
    }

    if (swd_write_word(DBG_HCSR, DBGKEY | C_DEBUGEN) != 0) {
        return -1;
    }

    // check status
    if (swd_read_dp(DP_CTRL_STAT, &status) != 0) {
        return -1;
    }

    if (status & (STICKYERR | WDATAERR)) {
        return -1;
    }

    return 0;
}

/**
 * @brief  读取核心寄存器
 * @note   读取ARM核心寄存器的值
 * @param  n: 寄存器编号
 * @param  val: 读取到的值
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_read_core_register(uint32_t n, uint32_t* val) {
    int i = 0, timeout = 100;

    if (swd_write_word(DCRSR, n) != 0) {
        return -1;
    }

    // wait for S_REGRDY
    for (i = 0; i < timeout; i++) {
        if (swd_read_word(DHCSR, val) != 0) {
            return -1;
        }

        if (*val & S_REGRDY) {
            break;
        }
    }

    if (i == timeout) {
        return -1;
    }

    if (swd_read_word(DCRDR, val) != 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief  写入核心寄存器
 * @note   写入ARM核心寄存器的值
 * @param  n: 寄存器编号
 * @param  val: 要写入的值
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_write_core_register(uint32_t n, uint32_t val) {
    int i = 0, timeout = 100;

    if (swd_write_word(DCRDR, val) != 0) {
        return -1;
    }

    if (swd_write_word(DCRSR, n | REGWnR) != 0) {
        return -1;
    }

    // wait for S_REGRDY
    for (i = 0; i < timeout; i++) {
        if (swd_read_word(DHCSR, &val) != 0) {
            return -1;
        }

        if (val & S_REGRDY) {
            return 0;
        }
    }

    return -1;
}

/**
 * @brief  等待目标停止
 * @note   等待目标核心进入停止状态
 * @param  None
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_wait_until_halted_ex(uint32_t max_retries) {
    uint32_t val;
    uint32_t i;

    for (i = 0; i < max_retries; i++) {
        if (swd_read_word(DBG_HCSR, &val) != 0) {
            return -1;
        }

        if (val & S_HALT) {
            return 0;
        }
    }

    return -1;
}

int8_t swd_wait_until_halted(void) {
    return swd_wait_until_halted_ex(MAX_TIMEOUT);
}

/**
 * @brief  执行Flash系统调用
 * @note   在目标核心上执行Flash算法函数并等待结果
 * @param  sysCallParam: 系统调用参数
 * @param  entry: 入口点地址
 * @param  arg1: 参数1
 * @param  arg2: 参数2
 * @param  arg3: 参数3
 * @param  arg4: 参数4
 * @retval 系统调用返回值
 */
int8_t swd_flash_syscall_launch(const program_syscall_t* sysCallParam, uint32_t entry, uint32_t arg1, uint32_t arg2, uint32_t arg3, uint32_t arg4) {
    DEBUG_STATE state = {{0}, 0};

    state.r[0]  = arg1;
    state.r[1]  = arg2;
    state.r[2]  = arg3;
    state.r[3]  = arg4;
    state.r[9]  = sysCallParam->static_base;
    state.r[13] = sysCallParam->stack_pointer;
    state.r[14] = sysCallParam->breakpoint;
    state.r[15] = entry;
    state.xpsr  = 0x01000000;

    if (swd_write_debug_state(&state) != 0) {
        return -1;
    }

    return 0;
}

swd_syscall_state_t swd_flash_syscall_poll(int32_t* result_r0) {
    uint32_t val;

    if (swd_read_word(DBG_HCSR, &val) != 0) {
        return SWD_SYSCALL_ERROR;
    }

    if ((val & S_HALT) == 0) {
        return SWD_SYSCALL_RUNNING;
    }

    if (swd_read_core_register(0, &val) != 0) {
        return SWD_SYSCALL_ERROR;
    }

    if (result_r0 != NULL) {
        *result_r0 = (int32_t) val;
    }

    return SWD_SYSCALL_DONE;
}

int32_t swd_flash_syscall_exec(const program_syscall_t* sysCallParam, uint32_t entry, uint32_t arg1, uint32_t arg2, uint32_t arg3, uint32_t arg4) {
    uint32_t result = 0;

    if (swd_flash_syscall_launch(sysCallParam, entry, arg1, arg2, arg3, arg4) != 0) {
        return -1;
    }

    if (swd_wait_until_halted() != 0) {
        return -1;
    }

    if (swd_read_core_register(0, &result) != 0) {
        return -1;
    }

    return (int32_t) result;
}

/**
 * @brief  SWD复位序列
 * @note   发送SWD复位序列
 * @param  None
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_reset(void) {
    uint8_t tmp_in[8];
    uint8_t i = 0;

    for (i = 0; i < 8; i++) {
        tmp_in[i] = 0xff;
    }

    SWJ_Sequence(51, tmp_in);
    return 0;
}

/**
 * @brief  SWD切换序列
 * @note   发送JTAG到SWD切换序列
 * @param  val: 切换序列值
 * @retval 0: 成功, -1: 失败
 */
static int8_t swd_switch(uint16_t val) {
    uint8_t tmp_in[2];
    tmp_in[0] = val & 0xff;
    tmp_in[1] = (val >> 8) & 0xff;
    SWJ_Sequence(16, tmp_in);
    return 0;
}

/**
 * @brief  读取SWD ID代码
 * @note   读取目标设备的ID代码
 * @param  id: 读取到的ID代码
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_read_idcode(uint32_t* id) {
    uint8_t tmp_in[1];
    uint8_t tmp_out[4];
    tmp_in[0] = 0x00;
    SWJ_Sequence(8, tmp_in);
    if (swd_read_dp(0, (uint32_t*) tmp_out) != 0) {
        return -1;
    }
    *id = (tmp_out[3] << 24) | (tmp_out[2] << 16) | (tmp_out[1] << 8) | tmp_out[0];
    return 0;
}

/**
 * @brief  JTAG到SWD转换
 * @note   执行从JTAG到SWD的转换序列
 * @param  None
 * @retval 0: 成功, -1: 失败
 */
static int8_t JTAG2SWD() {
    uint32_t tmp = 0;

    if (swd_reset() != 0) {
        return -1;
    }

    if (swd_switch(0xE79E) != 0) {
        return -1;
    }

    if (swd_reset() != 0) {
        return -1;
    }

    if (swd_read_idcode(&tmp) != 0) {
        return -1;
    }

    return 0;
}

/*
 * SWD 物理层重连：JTAG2SWD + DP 上电 + SELECT 清零。
 * swd_init_debug 与 swd_resync_debug_port 共用，避免 resync 缺步骤导致换口 poll 失败。
 */
static int8_t swd_dp_connect(void) {
    uint32_t tmp = 0;
    int      i;
    int      timeout = 100;

    if (JTAG2SWD() != 0) {
        return -1;
    }

    if (swd_write_dp(DP_ABORT, STKCMPCLR | STKERRCLR | WDERRCLR | ORUNERRCLR) != 0) {
        return -1;
    }

    if (swd_write_dp(DP_SELECT, 0) != 0) {
        return -1;
    }

    if (swd_write_dp(DP_CTRL_STAT, CSYSPWRUPREQ | CDBGPWRUPREQ) != 0) {
        return -1;
    }

    for (i = 0; i < timeout; i++) {
        if (swd_read_dp(DP_CTRL_STAT, &tmp) != 0) {
            return -1;
        }

        if ((tmp & (CDBGPWRUPACK | CSYSPWRUPACK)) == (CDBGPWRUPACK | CSYSPWRUPACK)) {
            break;
        }
    }

    if (i == timeout) {
        return -1;
    }

    if (swd_write_dp(DP_CTRL_STAT, CSYSPWRUPREQ | CDBGPWRUPREQ | TRNNORMAL | MASKLANE) != 0) {
        return -1;
    }

    if (swd_write_dp(DP_SELECT, 0) != 0) {
        return -1;
    }

    return 0;
}

/**
 * @brief  初始化SWD调试接口
 * @note   初始化调试端口并建立调试连接
 * @param  None
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_init_debug(void) {
    // init dap state with fake values
    dap_state.select = 0xffffffff;
    dap_state.csw    = 0xffffffff;
    swd_init();

    return swd_dp_connect();
}

void swd_dap_port_save(uint8_t port) {
    if (port >= SWD_DAP_PORT_MAX) {
        return;
    }

    s_dap_port_cache[port] = dap_state;
    s_dap_port_valid[port] = 1U;
}

void swd_dap_port_invalidate(uint8_t port) {
    if (port >= SWD_DAP_PORT_MAX) {
        return;
    }

    s_dap_port_valid[port] = 0U;
}

void swd_dap_port_invalidate_all(void) {
    uint8_t i;

    for (i = 0; i < SWD_DAP_PORT_MAX; i++) {
        s_dap_port_valid[i] = 0U;
    }
}

static int8_t swd_dap_port_restore_hw(uint8_t port) {
    const DAP_STATE *cached;
    uint32_t         csw;

    if ((port >= SWD_DAP_PORT_MAX) || (s_dap_port_valid[port] == 0U)) {
        return -1;
    }

    cached = &s_dap_port_cache[port];

    dap_state.select = 0xffffffffU;
    dap_state.csw    = 0xffffffffU;

    if (swd_write_dp(DP_SELECT, cached->select) != 0) {
        return -1;
    }

    csw = cached->csw;
    if (csw == 0xffffffffU) {
        csw = CSW_VALUE | CSW_SIZE32;
    }

    if (swd_write_ap(AP_CSW, csw) != 0) {
        return -1;
    }

    return 0;
}

/*
 * 换口轻量 resync（Step 2）：
 *   SwdsPort_Select 会 PORT_OFF 旧口，须完整 DP 重连；之后恢复该口缓存的 SELECT/CSW。
 *   相对 full swd_init_debug 跳过 dap 全局 invalidate，并恢复 AP 侧 CSW 缓存。
 */
int8_t swd_resync_debug_port(uint8_t port) {
    uint32_t hcsr;

    if ((port >= SWD_DAP_PORT_MAX) || (s_dap_port_valid[port] == 0U)) {
        return -1;
    }

    swd_init();

    if (swd_dp_connect() != 0) {
        return -1;
    }

    if (swd_dap_port_restore_hw(port) != 0) {
        return -1;
    }

    /* 目标可能在 RUNNING（片内擦写中），只验证 AP 可读，不要求 HALT */
    if (swd_read_word(DBG_HCSR, &hcsr) != 0) {
        return -1;
    }

    return 0;
}
/*

__attribute__((weak)) void swd_set_target_reset(uint8_t asserted)
{
    (asserted) ? PIN_nRESET_OUT(0) : PIN_nRESET_OUT(1);
}
*/
/**
 * @brief  设置目标复位状态
 * @note   控制目标设备的复位信号，通过软件复位实现
 * @param  asserted: 1-断言复位, 0-释放复位
 * @retval None
 */
void swd_set_target_reset(uint8_t asserted) {
    if (asserted != 0) {
        PIN_nRESET_OUT(0);   /* 硬件 nRST 拉低 */
    } else {
        PIN_nRESET_OUT(1);   /* 释放硬件 nRST */
        (void) swd_write_word(0xE000ED0C, 0x05FA0004);   /* AIRCR 软件复位（nRST 未接线时仍有效） */
    }
}

/*
 * I-1：对 port_mask 内各口同时拉低/释放 nRST（直接 GPIO，不经 SwdsPort_Select）。
 * 极性与 swd_set_target_reset 一致：BSRR=保持复位，BRR=释放。
 */
void swd_batch_nrst_pulse(uint8_t port_mask) {
    uint8_t              p;
    const SwdsPortPin_t *cfg;

    for (p = 0; p < SWDS_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if ((port_mask & (1U << p)) == 0) {
            continue;
        }
        cfg = &SwdsPort_Config[p];
        cfg->nrst_port->BSRR = cfg->nrst_pin;
    }
    delaymS(20);

    for (p = 0; p < SWDS_PORT_COUNT; p++) {
        if (!SWDS_PORT_ENABLED(p)) {
            continue;
        }
        if ((port_mask & (1U << p)) == 0) {
            continue;
        }
        cfg = &SwdsPort_Config[p];
        cfg->nrst_port->BRR = cfg->nrst_pin;
    }
    delaymS(5);
}

/**
 * @brief  设置目标状态（硬件复位版本）
 * @note   根据指定状态配置目标设备的调试状态
 * @param  state: 目标状态
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_set_target_state_hw(TARGET_RESET_STATE state) {
    int8_t ap_retries = 2;

    /* Calling swd_init prior to entering RUN state causes operations to fail. */
    if (state != RUN) {
        swd_init();
    }

    switch (state) {
        case RESET_HOLD:
            swd_set_target_reset(1);
            break;

        case RESET_RUN:
            swd_set_target_reset(1);
            delaymS(20);
            swd_set_target_reset(0);
            delaymS(20);
            swd_off();
            break;

        case RESET_PROGRAM:
            if (swd_init_debug() != 0) {
                return -1;
            }

            // Enable debug
            while (swd_write_word(DBG_HCSR, DBGKEY | C_DEBUGEN) != 0) {
                if (--ap_retries <= 0) {
                    return -1;
                }

                // Target is in invalid state?
                swd_set_target_reset(1);
                delaymS(20);
                swd_set_target_reset(0);
                delaymS(20);
            }

            // Enable halt on reset
            if (swd_write_word(DBG_EMCR, VC_CORERESET) != 0) {
                return -1;
            }

            // Reset again
            swd_set_target_reset(1);
            delaymS(20);
            swd_set_target_reset(0);
            delaymS(20);

            if (swd_wait_until_halted_ex(SWD_HALT_WAIT_MAX) != 0) {
                return -1;
            }

            // Disable halt on reset
            if (swd_write_word(DBG_EMCR, 0) != 0) {
                return -1;
            }

            break;

        case NO_DEBUG:
            if (swd_write_word(DBG_HCSR, DBGKEY) != 0) {
                return -1;
            }

            break;

        case DEBUG:
            if (JTAG2SWD() != 0) {
                return -1;
            }

            if (swd_write_dp(DP_ABORT, STKCMPCLR | STKERRCLR | WDERRCLR | ORUNERRCLR) != 0) {
                return -1;
            }

            // Ensure CTRL/STAT register selected in DPBANKSEL
            if (swd_write_dp(DP_SELECT, 0) != 0) {
                return -1;
            }

            // Power up
            if (swd_write_dp(DP_CTRL_STAT, CSYSPWRUPREQ | CDBGPWRUPREQ) != 0) {
                return -1;
            }

            // Enable debug
            if (swd_write_word(DBG_HCSR, DBGKEY | C_DEBUGEN) != 0) {
                return -1;
            }

            break;

        case HALT:
            if (swd_init_debug() != 0) {
                return -1;
            }

            // Enable debug and halt the core (DHCSR <- 0xA05F0003)
            if (swd_write_word(DBG_HCSR, DBGKEY | C_DEBUGEN | C_HALT) != 0) {
                return -1;
            }

            if (swd_wait_until_halted_ex(SWD_HALT_WAIT_MAX) != 0) {
                return -1;
            }

            break;

        case RUN:
            if (swd_write_word(DBG_HCSR, DBGKEY) != 0) {
                return -1;
            }

            swd_off();

        default:
            return -1;
    }

    return 0;
}

/**
 * @brief  设置目标状态（软件复位版本）
 * @note   根据指定状态配置目标设备的调试状态，使用软件复位
 * @param  state: 目标状态
 * @retval 0: 成功, -1: 失败
 */
int8_t swd_set_target_state_sw(TARGET_RESET_STATE state) {
    uint32_t val;

    /* Calling swd_init prior to enterring RUN state causes operations to fail. */
    if (state != RUN) {
        swd_init();   // 这行不屏蔽的话，无法软件复位程序
    }

    switch (state) {
        case RESET_HOLD:
            swd_set_target_reset(1);
            break;

        case RESET_RUN:
            swd_set_target_reset(1);
            delaymS(20);
            swd_set_target_reset(0);
            delaymS(20);
            swd_off();
            break;

        case RESET_PROGRAM:
            if (swd_init_debug() != 0) {
                return -1;
            }

            // Enable debug and halt the core (DHCSR <- 0xA05F0003)
            if (swd_write_word(DBG_HCSR, DBGKEY | C_DEBUGEN | C_HALT) != 0) {
                return -1;
            }

            if (swd_wait_until_halted_ex(SWD_HALT_WAIT_MAX) != 0) {
                return -1;
            }

            // Enable halt on reset
            if (swd_write_word(DBG_EMCR, VC_CORERESET) != 0) {
                return -1;
            }

            // Perform a soft reset
            if (swd_read_word(NVIC_AIRCR, &val) != 0) {
                return -1;
            }

            if (swd_write_word(NVIC_AIRCR, VECTKEY | (val & SCB_AIRCR_PRIGROUP_Msk) | SYSRESETREQ) != 0) {
                return -1;
            }

            delaymS(20);

            if (swd_wait_until_halted_ex(SWD_HALT_WAIT_MAX) != 0) {
                return -1;
            }

            // Disable halt on reset
            if (swd_write_word(DBG_EMCR, 0) != 0) {
                return -1;
            }

            break;

        case NO_DEBUG:
            if (swd_write_word(DBG_HCSR, DBGKEY) != 0) {
                return -1;
            }

            break;

        case DEBUG:
            if (JTAG2SWD() != 0) {
                return -1;
            }

            if (swd_write_dp(DP_ABORT, STKCMPCLR | STKERRCLR | WDERRCLR | ORUNERRCLR) != 0) {
                return -1;
            }

            // Ensure CTRL/STAT register selected in DPBANKSEL
            if (swd_write_dp(DP_SELECT, 0) != 0) {
                return -1;
            }

            // Power up
            if (swd_write_dp(DP_CTRL_STAT, CSYSPWRUPREQ | CDBGPWRUPREQ) != 0) {
                return -1;
            }

            // Enable debug
            if (swd_write_word(DBG_HCSR, DBGKEY | C_DEBUGEN) != 0) {
                return -1;
            }

            break;

        case HALT:
            if (swd_init_debug() != 0) {
                return -1;
            }

            // Enable debug and halt the core (DHCSR <- 0xA05F0003)
            if (swd_write_word(DBG_HCSR, DBGKEY | C_DEBUGEN | C_HALT) != 0) {
                return -1;
            }

            if (swd_wait_until_halted_ex(SWD_HALT_WAIT_MAX) != 0) {
                return -1;
            }

            break;

        case RUN:
            if (swd_write_word(DBG_HCSR, DBGKEY) != 0) {
                return -1;
            }

            swd_off();

        default:
            return -1;
    }

    return 0;
}
