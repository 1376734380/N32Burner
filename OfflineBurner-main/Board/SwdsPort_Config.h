#ifndef __SWDSPORT_CONFIG_H__
#define __SWDSPORT_CONFIG_H__

/*
 * 5 路独立 GPIO SWD 拓扑
 *
 * Port0：原单路 PB12/13/14 + PB0，无 STA 引脚。
 * Port1~4：CLK / DIO / STA 按硬件规定；DIO 为单线时 SWDIO-OUT 与 SWDIO-IN 同引脚。
 * Port3：CLK=PC13, DIO=PC14, STA=PC15（与 Port4 PB10 无冲突）。
 * Port1~4 nRST 硬件未单独引出，暂分配空闲 GPIO 供 SWD 复位时序使用。
 */

#define SWDS_PORT_COUNT 5

/*
 * 使能口位掩码：bitN=1 表示 PortN 参与检测/烧录。
 * 0x11 = Port0 + Port4（双路）
 * 0x17 = Port0 + Port1 + Port2 + Port4（四路，Port3 预留五路）
 * 0x1F = Port0～Port4 全五路（当前启用）
 */
#define SWDS_PORT_ENABLE_MASK 0x1FU
#define SWDS_PORT_ENABLED(p) (((SWDS_PORT_ENABLE_MASK >> (p)) & 1U) != 0U)

/* Port0：PB12/13/14 + PB0（原单路） */
#define SWDS0_SWCLK_PORT   GPIOB
#define SWDS0_SWCLK_PIN    GPIO_Pin_13
#define SWDS0_SWCLK_BIT    13
#define SWDS0_SWDIO_O_PORT GPIOB
#define SWDS0_SWDIO_O_PIN  GPIO_Pin_12
#define SWDS0_SWDIO_O_BIT  12
#define SWDS0_SWDIO_I_PORT GPIOB
#define SWDS0_SWDIO_I_PIN  GPIO_Pin_14
#define SWDS0_SWDIO_I_BIT  14
#define SWDS0_nRST_PORT    GPIOB
#define SWDS0_nRST_PIN     GPIO_Pin_0
#define SWDS0_nRST_BIT     0

/* Port1：CLK=PA15, DIO=PB3, STA=PB4 */
#define SWDS1_SWCLK_PORT   GPIOA
#define SWDS1_SWCLK_PIN    GPIO_Pin_15
#define SWDS1_SWCLK_BIT    15
#define SWDS1_SWDIO_O_PORT GPIOB
#define SWDS1_SWDIO_O_PIN  GPIO_Pin_3
#define SWDS1_SWDIO_O_BIT  3
#define SWDS1_SWDIO_I_PORT GPIOB
#define SWDS1_SWDIO_I_PIN  GPIO_Pin_3
#define SWDS1_SWDIO_I_BIT  3
#define SWDS1_nRST_PORT    GPIOB
#define SWDS1_nRST_PIN     GPIO_Pin_9
#define SWDS1_nRST_BIT     9
#define SWDS1_DONE_PORT    GPIOB
#define SWDS1_DONE_PIN     GPIO_Pin_4
#define SWDS1_DONE_BIT     4

/* Port2：CLK=PB5, DIO=PB6, STA=PB7 */
#define SWDS2_SWCLK_PORT   GPIOB
#define SWDS2_SWCLK_PIN    GPIO_Pin_5
#define SWDS2_SWCLK_BIT    5
#define SWDS2_SWDIO_O_PORT GPIOB
#define SWDS2_SWDIO_O_PIN  GPIO_Pin_6
#define SWDS2_SWDIO_O_BIT  6
#define SWDS2_SWDIO_I_PORT GPIOB
#define SWDS2_SWDIO_I_PIN  GPIO_Pin_6
#define SWDS2_SWDIO_I_BIT  6
#define SWDS2_nRST_PORT    GPIOB
#define SWDS2_nRST_PIN     GPIO_Pin_8
#define SWDS2_nRST_BIT     8
#define SWDS2_DONE_PORT    GPIOB
#define SWDS2_DONE_PIN     GPIO_Pin_7
#define SWDS2_DONE_BIT     7

/* Port3：CLK=PC13, DIO=PC14, STA=PC15 */
#define SWDS3_SWCLK_PORT   GPIOC
#define SWDS3_SWCLK_PIN    GPIO_Pin_13
#define SWDS3_SWCLK_BIT    13
#define SWDS3_SWDIO_O_PORT GPIOC
#define SWDS3_SWDIO_O_PIN  GPIO_Pin_14
#define SWDS3_SWDIO_O_BIT  14
#define SWDS3_SWDIO_I_PORT GPIOC
#define SWDS3_SWDIO_I_PIN  GPIO_Pin_14
#define SWDS3_SWDIO_I_BIT  14
#define SWDS3_nRST_PORT    GPIOA
#define SWDS3_nRST_PIN     GPIO_Pin_0
#define SWDS3_nRST_BIT     0
#define SWDS3_DONE_PORT    GPIOC
#define SWDS3_DONE_PIN     GPIO_Pin_15
#define SWDS3_DONE_BIT     15

/* Port4：CLK=PB11, DIO=PB10, STA=PB2 */
#define SWDS4_SWCLK_PORT   GPIOB
#define SWDS4_SWCLK_PIN    GPIO_Pin_11
#define SWDS4_SWCLK_BIT    11
#define SWDS4_SWDIO_O_PORT GPIOB
#define SWDS4_SWDIO_O_PIN  GPIO_Pin_10
#define SWDS4_SWDIO_O_BIT  10
#define SWDS4_SWDIO_I_PORT GPIOB
#define SWDS4_SWDIO_I_PIN  GPIO_Pin_10
#define SWDS4_SWDIO_I_BIT  10
#define SWDS4_nRST_PORT    GPIOA
#define SWDS4_nRST_PIN     GPIO_Pin_3
#define SWDS4_nRST_BIT     3
#define SWDS4_DONE_PORT    GPIOB
#define SWDS4_DONE_PIN     GPIO_Pin_2
#define SWDS4_DONE_BIT     2

#define SWDS_PORT_ENTRY(swclk_p, swclk_pin, swclk_bit, \
                        sdio_o_p, sdio_o_pin, sdio_o_bit, \
                        sdio_i_p, sdio_i_pin, sdio_i_bit, \
                        nrst_p, nrst_pin, nrst_bit, \
                        done_p, done_pin, done_bit, has_done) \
    { (swclk_p), (swclk_pin), (swclk_bit), \
      (sdio_o_p), (sdio_o_pin), (sdio_o_bit), \
      (sdio_i_p), (sdio_i_pin), (sdio_i_bit), \
      (nrst_p), (nrst_pin), (nrst_bit), \
      (done_p), (done_pin), (done_bit), (has_done) }

#endif /* __SWDSPORT_CONFIG_H__ */
