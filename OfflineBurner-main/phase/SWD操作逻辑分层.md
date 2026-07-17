# SWD 操作逻辑分层

> **适用工程**：`OfflineBurner-main`（N32 多路并行离线烧录器）  
> **相关源码**：`Library/CMSIS-DAP/Config/DAP_config.h`、`Library/CMSIS-DAP/Source/SW_DP.c`、`Library/CMSIS-DAP/Source/SW_DP_multi.c`、`Library/CMSIS-DAP/Source/DAP.c`、`Arithmetic/SWD/SWD_host.c`、`Board/SwdsPort.c`、`Board/SwdsPort_Bitbang.h`、`Board/SwdsPort_Config.h`、`Task/Task_Burner.c`、`Arithmetic/N32WB03x/N32WB03x_flash.c`  
> **整理目的**：分阶段阅读程序时，说明本工程 SWD 烧录相关操作的分层结构、各层职责，以及每一层的主要函数。从 GPIO 寄存器位操作到烧录业务调度，自底向上共 6 层。另见 [`SWD多口Lockstep写.md`](SWD多口Lockstep写.md)。

---

## 一、分层总览

本工程 **没有硬件 SWD 外设**，Host 侧全程用 GPIO bit-bang 模拟 SWD。多路时默认仍是 Host **串行**服务各口；目标片内擦写可并行。另有一条 **Lockstep 多口写** 旁路：对「相同写事务」在同一时钟沿驱动多个单线口（见下文 Multi-Write）。

```text
L5  烧录调度 / 芯片算法业务
    Task_Burner.c · N32WB03x_flash.c · (STM32 flash blob 路径)
        ↑
L4  多路端口选通与当前引脚上下文
    SwdsPort.c → g_swd_active；SwdsPort_SetupMask（多口同时保持 SWD 脚）
        ↑
L3  目标控制与 Flash 算法执行（Host 业务 API）
    SWD_host.c：建链、halt/run、syscall launch/poll、读写内存
    以及 swd_write_memory_multi（多口同内容写）
        ↑
L2  DP/AP 访问与块传输
    SWD_host.c：read/write dp/ap/word/block/burst
        ↑
L1  SWD 协议事务（一次完整传输）
    SW_DP.c：SWD_Transfer / SWJ_Sequence
    SW_DP_multi.c：SWD_TransferWriteMulti（仅写、分口采 ACK）
        ↑
L0  GPIO 位操作（寄存器）
    DAP_config.h：PIN_* / PORT_*（单口）
    SwdsPort_Bitbang.h：Mask 原语（多口 lockstep）
```

### 关于「读 / 写」二分

- **L2 及协议事务层**：可以明确按读 / 写划分（`SWD_Transfer` 靠 RnW 位分支）。
- **L0 物理层**：不止读写，还有空时钟、方向切换、复位。
- **L3/L5 业务层**：还有建链、halt/run、launch/poll，不宜只归为读写。

更干净的横切分类是：**数据读、数据写、建链/复位、算法 launch-poll**。

---

## 二、L0 — GPIO 寄存器层

**文件**：`Library/CMSIS-DAP/Config/DAP_config.h`  
**对象**：全局 `g_swd_active`（当前活动口的引脚描述）  
**寄存器**：STM32F103 GPIO 的 `BSRR` / `BRR` / `IDR` / `CRL` / `CRH`

本层没有「读事务 / 写事务」概念，只有对当前活动口引脚的置位、清零、采样与模式切换。

| 函数 | 作用 |
|------|------|
| `DAP_GPIO_SetMode` | 改引脚模式（写 CRL/CRH） |
| `DAP_SWDIO_SINGLE_PIN` | 判断当前口是否单线 SWDIO |
| `PORT_SWD_SETUP` | 配置 SWCLK/SWDIO/nRST 为 SWD 模式 |
| `PORT_OFF` | 全部相关引脚 High-Z |
| `PIN_SWCLK_TCK_SET` / `CLR` | SWCLK 拉高 / 拉低 |
| `PIN_SWCLK_TCK_IN` | 读 SWCLK |
| `PIN_SWDIO_TMS_SET` / `CLR` / `IN` | SWDIO 作 TMS 时的置位 / 清零 / 读 |
| `PIN_SWDIO_OUT` | 写 SWDIO 一位（BSRR/BRR） |
| `PIN_SWDIO_IN` | 读 SWDIO 一位（IDR） |
| `PIN_SWDIO_OUT_ENABLE` / `DISABLE` | 单线口切输出 / 输入 |
| `PIN_nRESET_IN` / `OUT` | 目标 nRST |

### Multi-Write 扩展（L0 Mask）

**文件**：`Board/SwdsPort_Bitbang.h`

| 函数 | 作用 |
|------|------|
| `SwdsPort_MultiWriteEligibleMask` | 只保留使能且单线的口（排除 Port0 双线） |
| `SwdsPort_MaskSwdioOut` / `MaskSwclkLow/High` | 同一 bit 时间内驱动 mask 内各口 |
| `SwdsPort_MaskSwdioIn` | 分口采样 SWDIO |
| `SwdsPort_MaskSwdioOutEnable/Disable` | 单线口统一切方向 |
| `SwdsPort_SetupMask`（在 `SwdsPort.c`） | 多口同时 `PORT_SWD_SETUP`，不 High-Z 兄弟口 |

典型写法：

```c
g_swd_active.swdio_o_port->BSRR = g_swd_active.swdio_o_pin;  // 拉高
g_swd_active.swdio_o_port->BRR  = g_swd_active.swdio_o_pin;  // 拉低
bit = (g_swd_active.swdio_i_port->IDR & g_swd_active.swdio_i_pin) ? 1U : 0U;
```

### `g_swd_active` 是什么

`g_swd_active` 类型为 `SwdsPortPin_t`（见 `Board/SwdsPort.h`），是**当前活动 SWD 口整套引脚的副本**。其中：

| 字段 | 含义 |
|------|------|
| `swdio_o_port` | SWDIO **输出**脚所属 GPIO 口（如 `GPIOB`） |
| `swdio_o_pin` | 引脚掩码（如 `GPIO_Pin_12`） |
| `swdio_o_bit` | 引脚号 0～15（改 CRL/CRH 用） |
| `swdio_i_port` / `pin` / `bit` | SWDIO **输入**脚（双线口与输出不同；单线口相同） |
| `swclk_*` / `nrst_*` / `done_*` | 时钟、复位、完成指示脚 |

CMSIS-DAP 底层不关心「第几路」，只操作 `g_swd_active`；换口由 L4 的 `SwdsPort_Select` 完成拷贝。

---

## 三、L1 — SWD 协议事务层

**文件**：`Library/CMSIS-DAP/Source/SW_DP.c`  
**依赖**：L0 的 `PIN_*`  
**时序宏**（本层原子动作）：

| 宏 | 作用 |
|----|------|
| `SW_CLOCK_CYCLE` | 空时钟一拍（turnaround / idle） |
| `SW_WRITE_BIT` | 写一位：先驱动 SWDIO，再 SWCLK 下降→上升 |
| `SW_READ_BIT` | 读一位：SWCLK 下降→采样→上升 |

### 主要函数

| 函数 | 作用 |
|------|------|
| `SWJ_Sequence` | 发任意 bit 流（line reset、JTAG→SWD 切换序列） |
| `SWD_Sequence` | 连续读 / 写若干 bit |
| `SWD_TransferFast` | 一次完整 DP/AP 传输（快时钟路径） |
| `SWD_TransferSlow` | 一次完整 DP/AP 传输（慢时钟路径） |
| `SWD_Transfer` | 按 `DAP_Data.fast_clock` 选择 Fast / Slow |
| `SWD_TransferWriteMulti` | 多口 lockstep **写**事务；Request/Data 同源，ACK 分口采样（`SW_DP_multi.c`） |

### 一次 `SWD_Transfer` 的结构

```text
Start | APnDP | RnW | A[3:2] | Parity | Stop | Park
  → turnaround（切方向）
  → ACK[2:0]
  → 读或写 DATA[31:0] + Parity
```

- **RnW = 0（写）**：ACK 后 Host 再发 32 bit 数据  
- **RnW = 1（读）**：ACK 后 Target 回 32 bit 数据  

### 时钟配置（`DAP.c`）

| 函数 | 作用 |
|------|------|
| `DAP_Setup` | 初始化 DAP 默认参数 |
| `DAP_SetSWJClock` | 设置 SWCLK 频率（影响走 Fast 还是 Slow） |

本工程默认约 18 MHz 走 fast 路径；单线口可通过 `DAP_SINGLE_LINE_FAST_PATH` 配置。

---

## 四、L2 — DP / AP / 内存访问层

**文件**：`Arithmetic/SWD/SWD_host.c`  
**依赖**：`SWD_Transfer`；块写/块读快路径则直接内联 L0 寄存器操作（跳过函数调用链）

本层是最适合按「读 / 写」二分的一层。

### 传输封装

| 函数 | 作用 |
|------|------|
| `swd_transfer_retry` | 对 `SWD_Transfer` 在 WAIT 时重试（最多 `MAX_SWD_RETRY`） |

### DP / AP 寄存器

| 写 | 读 |
|----|----|
| `swd_write_dp` | `swd_read_dp` |
| `swd_write_ap` | `swd_read_ap` |

AP 访问前会先写 `DP_SELECT`（选 AP 与 bank）。

### 目标内存（经 MEM-AP：CSW / TAR / DRW）

| 写 | 读 |
|----|----|
| `swd_write_data` | `swd_read_data` |
| `swd_write_word` | `swd_read_word` |
| `swd_write_byte` | `swd_read_byte` |
| `swd_write_block` | `swd_read_block` |
| `swd_drw_write_burst_fast` | `swd_drw_read_burst_fast` |
| `swd_write_memory` | `swd_read_memory` |

对外最常用：`swd_write_memory` / `swd_read_memory`。  
快路径 `swd_drw_*_burst_fast` 把 L0～L1 内联为 `FB_WR` / `FB_RD` / `FB_CYC` 宏，直接写 `BSRR`/`BRR`/`IDR`。

多口同内容写：`swd_write_memory_multi`（先串行对齐各口 CSW/TAR，再 `SWD_TransferWriteMulti` 爆发写 DRW）。开关：`BURNER_SWD_MULTI_WRITE_ENABLE`（默认 1）。统计：`swd_multi_stats.hit_bytes` / `fallback_cnt`。

---

## 五、L3 — 建链 / 复位 / 核控制 / 算法执行

**文件**：仍为 `Arithmetic/SWD/SWD_host.c`  
**语义**：从「读写某个地址」上升到「让目标进入可烧录状态并执行片内算法」。

### 建链与多路会话

| 函数 | 作用 |
|------|------|
| `swd_init` / `swd_off` | 打开 / 关闭当前口 SWD GPIO |
| `swd_reset` | 发 line reset（多 bit 1） |
| `swd_switch` | 发切换序列（如 `0xE79E`） |
| `JTAG2SWD` | reset → switch → reset → 读 ID |
| `swd_read_idcode` | 读 DP IDCODE |
| `swd_dp_connect` | JTAG2SWD + DP 上电 + SELECT 清零 |
| `swd_init_debug` | 完整建链 |
| `swd_resync_debug_port` | 换口后的轻量重连（多路 poll 优化） |
| `swd_dap_port_save` | 保存某口 DAP 状态（SELECT/CSW） |
| `swd_dap_port_invalidate` / `_all` | 使缓存失效 |
| `swd_dap_port_restore_hw` | 恢复 SELECT/CSW 到硬件 |

### 复位与运行状态

| 函数 | 作用 |
|------|------|
| `swd_set_target_reset` | 拉 / 放 nRST（必要时写 AIRCR） |
| `swd_batch_nrst_pulse` | 多口同时复位脉冲 |
| `swd_set_target_state_hw` | 硬件路径：halt / run / reset+debug 等 |
| `swd_set_target_state_sw` | 软件路径：halt / run / reset+debug 等 |

### 核寄存器与 Flash syscall

| 函数 | 作用 |
|------|------|
| `swd_write_debug_state` | 写 R0～R15、xPSR |
| `swd_read_core_register` | 经 DCRSR/DCRDR 读核寄存器 |
| `swd_write_core_register` | 经 DCRSR/DCRDR 写核寄存器 |
| `swd_wait_until_halted` / `_ex` | 轮询 DHCSR 直到 halt |
| `swd_flash_syscall_launch` | 设参数、清 halt，启动目标 RAM 算法 |
| `swd_flash_syscall_poll` | 轮询是否完成，取出 R0 结果 |
| `swd_flash_syscall_exec` | launch + 阻塞等到结束 |

**擦除 / 编程对 Host 的核心形态**：`launch` 后目标片内执行，Host 用 `poll` 等待；等待期间调度器可切到其他口。

---

## 六、L4 — 多路端口层

**文件**：`Board/SwdsPort.c`、`Board/SwdsPort_Config.h`、`Board/SwdsPort.h`  
**作用**：决定 L0 操作的是哪一路物理脚。

| 函数 / 对象 | 作用 |
|-------------|------|
| `SwdsPort_Config[]` | 五路引脚静态表（由 Config 宏填充） |
| `g_swd_active` | 当前活动口引脚副本 |
| `SwdsPort_Init` | 开 GPIO 时钟、初始化 DONE 脚、全口 Off |
| `SwdsPort_Select` | 切到某口：旧口 `PORT_OFF` → 拷贝 Config → `PORT_SWD_SETUP` |
| `SwdsPort_SetupMask` | 多口同时配置 SWD 脚（lockstep 写前用；`s_active_port=0xFF`） |
| `SwdsPort_OffAll` | 使能口全部 High-Z |
| `SwdsPort_ReapplySwdClock` | 按单线 / 双线重设 SWJ 时钟 |
| `SwdsPort_GetActive` | 查询当前活动口编号 |
| `SwdsPort_DoneSet` | 点亮 / 熄灭某口 DONE 指示 |

### 单线 vs 双线

| 类型 | 口 | SWDIO |
|------|----|-------|
| 双线 | Port0 | 输出 PB12、输入 PB14（`o` ≠ `i`） |
| 单线 | Port1～4 | 同一根脚既出又进（`o` == `i`），靠改模式切方向 |

使能掩码见 `SWDS_PORT_ENABLE_MASK`（当前可为全五路 `0x1F`）。

---

## 七、L5 — 烧录业务层

**文件**：`Task/Task_Burner.c`、`Arithmetic/N32WB03x/N32WB03x_flash.c` 等  
**作用**：在多路状态机里组合调用 L3/L4，完成探测、擦写、校验。

### 调度 / 检测（`Task_Burner.c`）

典型会调用：

- `SwdsPort_Select` / `SwdsPort_DoneSet`
- `swd_init_debug` / `swd_resync_debug_port` / `swd_dap_port_save`
- `swd_read_idcode`
- `swd_set_target_reset` / `swd_batch_nrst_pulse`
- `Burner_SwdEnsureReady`（内部封装建链 / resync）
- N32 / STM32 的 erase / write / verify 的 launch 与 poll

多路交错调度入口：`Burner_TaskInterleave()`（突发调度，同一 tick 内尽量连续推进各活跃口）。

编程短屏障（`BURNER_SWD_MULTI_WRITE_ENABLE`）：`Burner_TryMultiProgPrepare()` 在交错前检测「多口同处 `PROG_SPI_READ` 且 `FinishSize` 相同」→ SPI 读一次 → `n32wb03x_write_prepare_staged_multi` → 各口仅 `write_launch`。失败则回退原单口路径。计量字段：`BurnerCtrl[].Info.ProgRamWriteMs`。

### N32 算法封装（`N32WB03x_flash.c`）

| 函数 | SWD 用途 |
|------|----------|
| `n32wb03x_erase_launch` | 启动片内擦除算法 |
| `n32wb03x_write_prepare` / `_staged` | `swd_write_memory` 把数据写入目标 RAM 缓冲区 |
| `n32wb03x_write_prepare_staged_multi` | 多口 lockstep 写同一 RAM 缓冲偏移 |
| `n32wb03x_write_launch` | 启动片内编程算法 |
| `n32wb03x_read_launch` / `read_finish` | 目标读 QFlash，Host 再取回 |
| `n32wb03x_verify_launch` / `_ex` | 启动片内 CRC 校验 |
| `n32wb03x_qflash_call` / `_launch` | 对 QFlash 算法入口的 syscall 封装 |
| `n32wb03x_ram_call` | 对 RAM 入口的 syscall 封装 |

STM32 路径类似：下载 Flash 编程 blob → Init / Erase / Program → `swd_flash_syscall_*`。

---

## 八、按「读 / 写」横切对照

| 层级 | 写相关 | 读相关 | 其它 |
|------|--------|--------|------|
| L0 | `PIN_SWDIO_OUT`、各类 SET | `PIN_SWDIO_IN` | 空时钟、方向切换、nRST |
| L1 | `SWD_Transfer` 写路径、`SW_WRITE_BIT` | `SWD_Transfer` 读路径、`SW_READ_BIT` | `SW_CLOCK_CYCLE`、`SWJ_Sequence` |
| L2 | `swd_write_*`、`*_write_burst_fast` | `swd_read_*`、`*_read_burst_fast` | — |
| L3 | 写核寄存器、写 RAM、launch | 读 ID、读 halt、poll R0 | 建链、复位、换口会话 |
| L4 | — | — | 选口、更新 `g_swd_active` |
| L5 | 编程 / 擦除准备与启动 | 校验 / 读回 / 探测 | 多路调度与状态机 |

---

## 九、读代码建议入口

| 想弄清的问题 | 从哪里看 |
|--------------|----------|
| 脚怎么拧、寄存器怎么写 | `DAP_config.h` 的 `PIN_*` |
| 一次 SWD 包长什么样 | `SW_DP.c` 的 `SWD_Transfer` |
| 怎么读写目标内存 | `SWD_host.c` 的 `swd_read/write_memory` |
| 怎么擦写 Flash | `swd_flash_syscall_launch/poll` + `n32wb03x_*_launch` |
| 多路怎么切换 | `SwdsPort_Select` + `Burner_TaskInterleave` |

---

## 十、相关文档

- [`单路烧录流程.md`](单路烧录流程.md) — 外层状态机与内层烧录步骤  
- [`任务调度与计时中断.md`](任务调度与计时中断.md) — SysTick 与协作式任务  
- [`USB模式流程.md`](USB模式流程.md) — U 盘模式与烧录锁定  
- [`SWD多口Lockstep写.md`](SWD多口Lockstep写.md) — 多口同步写方案、开关与验收  
- [`../烧录器详细运行过程.md`](../烧录器详细运行过程.md) — 多路完整运行过程  
- [`../真并行烧录器规划与进度.md`](../真并行烧录器规划与进度.md) — 突发调度与换口 resync  
