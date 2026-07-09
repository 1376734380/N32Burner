# STM32 优化合入记录

本文档记录 **N32 优化后** 针对 **STM32（FlashBlob + `target_flash_*`）** 路径已合入工程的改动、宏开关、涉及文件与实测备注。

**关联文档：**

| 文档 | 关系 |
|------|------|
| [`N32优化后STM32优化方案.md`](N32优化后STM32优化方案.md) | 方案总表与待办 |
| [`4096编程块实施记录.md`](4096编程块实施记录.md) | 128K 4096 块早期合入 |
| [`N32多路并行烧录改动记录.md`](N32多路并行烧录改动记录.md) | N32 侧同类优化参考 |

**文档版本**：1.1  
**记录日期**：2026-07-03  
**适用工程**：`OfflineBurner-main`（四路 SWD 离线烧录器，`BURNER_INTERLEAVE_ENABLE=1`）

---

## 1. 合入总览

| 编号 | 名称 | 阶段 | 状态 | 主要文件 |
|------|------|------|------|----------|
| **S-I1** | FLASH_INIT 步骤合并 | Init | ✅ | `Task/Task_Burner.c` |
| **S-I2** | Fast Path 跳过 algo 注入 | Init | ✅ | `Task/Task_Burner.c`、`Arithmetic/SWD/SWD_flash.c` |
| **S-I3** | 首路 CHIP_PROBE 后写 Session Cache | Init | ✅ | `Task/Task_Burner.c` |
| **S-I4** | 跨批次 Session Cache | Init | ✅ | `Task/Task_Burner.c` |
| **S-I5** | OPT 重连轮询缩短（≈S-P0-2） | Init/探测 | ✅ | `Task/Task_Burner.h`、`Task/Task_Burner.c` |
| **S-I6** | 合并 `BR_STEP_SWD_INIT` | Init/调度 | ✅ | `Task/Task_Burner.c` |
| **S-P0-1** | 无 RDP 跳过 OPT 擦除 | 探测 | ✅ | `Task/Task_Burner.c` |
| **S-P1-1** | 512/1024K 算法 4096 buffer | 编程 | ✅ blob 已替换；1024 未挂 `flash_blob` |
| **S-E2** | 扇区擦除调度合并 | 擦除 | ✅ | `Task/Task_Burner.c` |
| **S-F1** | AutoRun=1 跳过 UNINIT | 收尾 | ✅ | `Task/Task_Burner.c`、`Task/Task_Burner.h` |
| **S-F2** | STM32 轻量 AUTORUN | 收尾 | ✅ | `Task/Task_Burner.c`、`Task/Task_Burner.h` |
| **S-F0** | 关闭 P2-C 批量收尾（`BATCH_FINISH_ENABLE=0`） | 多路稳定性 | ✅ | `Task/Task_Burner.h` |
| **S-T1** | 关闭目标 IWDG kick | 编程/SWD | ✅ | `Arithmetic/BurnerConfig.h`、`Arithmetic/SWD/SWD_flash.c` |
| **S-T3** | STM32 `StageMs` 埋点 | 观测 | ✅ | `Task/Task_Burner.c` |

**尚未合入（方案中仍待做）：** S-P0-3、S-E1、S-E3、S-P1-2、S-T2、S-F3、S-D*、S-V*（用法层）

---

## 2. 宏开关一览（`Task/Task_Burner.h` / `BurnerConfig.h`）

| 宏 | 默认值 | 对应项 | 说明 |
|----|--------|--------|------|
| `BURNER_SKIP_UNINIT_ON_AUTORUN` | `1` | S-F1 | `autoRun=1` 时跳过 Flash 算法 uninit |
| `BURNER_LITE_AUTORUN` | `1` | S-F2 | 收尾用 resync + 直接复位，不 full `swd_init_debug` |
| `BURNER_BATCH_FINISH_ENABLE` | **`0`** | **S-F0** | P2-C 批量收尾；**`1` 时多路最后一路易失败**，当前关 |
| `BURNER_SESSION_CACHE_EARLY_SAVE` | `1` | S-I3 | 批次首路 CHIP_PROBE 完成后写 STM32 Session Cache |
| `BURNER_SESSION_CACHE_PERSIST` | `1` | S-I4 | bin 未变时跨批次保留 Cache；首路可走 Probe Fast Path |
| `BURNER_MERGE_SWD_INIT_STEP` | `1` | S-I6 | 文档标记；已移除 `BR_STEP_SWD_INIT` 枚举与分支 |
| `BURNER_ERASE_SCHED_MERGE` | `1` | S-E2 | 扇区擦除 launch/poll 同 tick 合并 |
| `BURNER_ERASE_MERGE_MAX_SECTORS` | `4` | S-E2 | 单次 `RunStep` 内最多连续合并扇区数 |
| `BURNER_OPT_RECONNECT_RETRY_COUNT` | `100` | S-I5 | OPT 解锁后 SWD 重连次数 |
| `BURNER_OPT_RECONNECT_DELAY_MS` | `10` | S-I5 | 每次重连间隔 ms |
| `BURNER_TARGET_IWDG_KICK` | `0` | S-T1 | `0`=编程 launch 前不写目标 `IWDG_KR` |
| `FLASH_PROGRAM_CHUNK_SIZE` | `4096` | （早期） | `BurnerConfig.h`；与 128/512/1024 blob 一致 |

---

## 3. 分项说明

### 3.1 Init（S-I1～S-I6）

**S-I1 — FLASH_INIT 合并**  
- STM32 `BR_STEP_FLASH_INIT`：`reset` + `algo_dl`（Fast Path 可跳过）+ `launch` 同 tick 完成，仅 `init_poll` yield。  
- 减少多路每口约 2 次换口/调度 tick。

**S-I2 — Fast Path algo cache**  
- `SWD_flash.c`：按口 `target_flash_algo_cache`；`Burner_UseFastPath` 时跳过 `algo_dl`，poll 失败回退重下。  
- 同批次第 2～N 口 Init 可省 **~80～200 ms/口**（首路仍完整 Init）。

**S-I3 — Session Cache 提前写入**  
- 批次首路 `BR_STEP_CHIP_PROBE` 完成（含 OPT 解锁路径）后调用 `Burner_SessionCacheSaveStm32`。  
- 同批次后续路可走 `Burner_Stm32ProbeFastPath`，跳过完整 DBGMCU/FlashSize 探测。

**S-I4 — 跨批次 Cache**  
- `Burner_BatchBegin`：`ready_count<=1` 且 bin 与 Cache 一致时 **不清** Cache。  
- `Burner_Stm32ProbeFastPath`：跨批次首路也可复用 Cache。  
- 连续 autoBurn 同 bin 每批首路可省 **~50～150 ms**。

**S-I5 / S-P0-2 — OPT 重连缩短**  
- `Burner_UnlockOptAndReadFlashSize`：`100×Delay(10)`，上限 **1 s**（原 200×10 ms = 2 s）。  
- 仅走 RDP/OPT 解锁路径时有收益；无 RDP 量产 **无 OPT 路径**。

**S-I6 — 移除 SWD_INIT 空转步**  
- 删除 `BR_STEP_SWD_INIT`；`BR_STEP_ENTRY` 后直接 `BR_STEP_READ_ID`。  
- `step_retry` 改为 `BR_STEP_READ_ID`。  
- 每口少 1 个调度 tick（~10 ms）。

---

### 3.2 探测（S-P0-1）

**S-P0-1 — 无 RDP 跳过 OPT 擦除**  
- `Burner_TargetRdpActive()`：读 OBR RDPRT（F0/F1/F3: `0x4002201C`，F2/F4: `0x40023C14`）。  
- 仅 RDP 有效时走 `BR_STEP_OPT_UNLOCK`；否则 `Burner_TryRecoverFlashSize`（Session Cache + 短重试）。  
- 无 RDP 的 128K 量产：**Init 内无 OPT**，单路不再白等 1～3 s。

---

### 3.3 擦除（S-E2）

**S-E2 — 扇区擦除调度合并**  
- 新增：`Burner_Stm32EraseSectorLaunch`、`Burner_Stm32EraseSectorLaunchPoll`、`Burner_Stm32EraseTryMergeNext`。  
- 非扇区边界地址 **while 步进**，不每步 yield。  
- `launch` 后同 tick 首次 `poll`；`poll` DONE 后同 tick 发起下一扇区（最多 `BURNER_ERASE_MERGE_MAX_SECTORS` 次）。  
- 片内擦除时间不变；收益在 **多路换口/调度边际**（几十～一两百 ms 量级）。

---

### 3.4 编程（S-P1-1、S-T1、S-T3）

**S-P1-1 — 算法 4096 buffer（blob 文件）**

| 算法文件 | `program_buffer_size` | `flash_blob` 映射 |
|----------|----------------------|-------------------|
| `STM32F10x_128.c` | `0x1000` (4096) | DevId `0x410` 等 |
| `STM32F10x_512.c` | `0x1000` (4096) | `0x414` / `0x418` |
| `STM32F10x_1024.c` | `0x1000` (4096) | **未挂接**（编译进工程但运行时不用） |

Host：`FLASH_PROGRAM_CHUNK_SIZE=4096`，`Burner_Stm32ProgramBlock` 分 4×1024 staging。

**S-T1 — 关闭目标 IWDG kick**  
- 烧录器 **主机未使用 IWDG**；原逻辑在每次 `target_flash_program_launch_only` 前 SWD 写目标 `0x40003000`。  
- `BURNER_TARGET_IWDG_KICK=0` 时跳过；目标固件 **已开 IWDG** 时须改回 `1`。

**S-T3 — STM32 StageMs**  
- `BR_STEP_PROG_SPI_READ` / `Burner_ExePort`：`Burner_Stm32ProgramBlock` 墙钟累加 `StageMs`。  
- `ProgMs − StageMs` ≈ 片内 poll 等待 + 多路排队；**不缩短 FinishTime**，用于分析瓶颈。

---

### 3.5 收尾（S-F1、S-F2）

**S-F1 — 跳过 UNINIT**  
- `BR_STEP_UNINIT`：STM32 且 `autoRun=1` 时不调用 `target_flash_uninit_launch`。  
- `Burner_ExePort` 同步。N32 本就无 STM32 式 uninit。  
- 收益在 **FinishTime 尾部**；**不计入** `InitMs`/`EraseMs`/`ProgMs`。

**S-F2 — 轻量 AUTORUN**  
- `Burner_TargetAutorunReset`：N32/STM32 均直接 `swd_set_target_reset(0)`。  
- `BR_STEP_AUTORUN`：全目标 `swd_poll_only` + `swd_resync_debug_port`。  
- 同上，主要缩短收尾；单线口须实测目标能否正常跑程序。

### 3.6 多路稳定性（S-F0）— 关闭 `BURNER_BATCH_FINISH_ENABLE`

**背景（P2-C）**  
`BURNER_BATCH_FINISH_ENABLE=1` 时，编程完成的路进入 `BR_STEP_BATCH_WAIT`，等最慢一路齐后再统一 `UNINIT`/`AUTORUN`，本意是减少收尾交错。

**现象（2026-07-02 实测）**

| 配置 | 现象 |
|------|------|
| `BURNER_BATCH_FINISH_ENABLE **1**` | 多路烧录时 **最后一路必败**（二路→Port2，四路→Port4）；`ErrorList[0]` 多为 `FLASH_PROGRAM`，重试后 `READ_FAIL` |
| `BURNER_BATCH_FINISH_ENABLE **0**` | **三路/四路均可成功**；各口编程结束后 **立即** 走 `UNINIT`→`AUTORUN`→`FINISH`，不再 `BATCH_WAIT` |

**根因（与硬件无关，同板换宏即可复现）**

1. 快口先进入 `BATCH_WAIT` 后仍留在 `s_active_mask`，`Burner_TaskInterleave` **每轮仍对其 `SwdsPort_Select`**，会 `PORT_OFF` 正在编程的慢口 SWD。
2. 慢口（多为单线 Port2/Port4）在 `PROG_POLL` 时 poll 机会被稀释，换口 `swd_resync_debug_port`（含 JTAG2SWD）易打断片内 RUNNING 的 `ProgramPage`。
3. 失败多出现在编程后期（如 `FinishSize=25×4096`），与快口已进入 `BATCH_WAIT` 时段重合。

**合入决策**

- `Task/Task_Burner.h`：`BURNER_BATCH_FINISH_ENABLE` 由 **`1` 改为 `0`**（当前工程默认值）。
- **不删** P2-C 代码（`#if BURNER_BATCH_FINISH_ENABLE` 保留），待修复「BATCH_WAIT 口不占 SWD 调度」后再开。

**代价**

- 多路收尾不再齐步走；快口先 `AUTORUN`，`BatchTotalMs` 与最慢口 `FinishTime` 差可能略大（通常可接受）。
- 与关宏前相比，**多路烧录成功率**优先。

**涉及文件**：`Task/Task_Burner.h`（仅宏默认值；`Task_Burner.c` 逻辑未改）

---

## 4. 涉及文件清单

| 文件 | 改动性质 |
|------|----------|
| `Task/Task_Burner.c` | 状态机：Init/探测/擦除/编程/收尾/Session Cache |
| `Task/Task_Burner.h` | 宏开关、计时字段注释 |
| `Arithmetic/SWD/SWD_flash.c` | algo cache（S-I2）、IWDG kick（S-T1） |
| `Arithmetic/SWD/SWD_flash.h` | algo cache API |
| `Arithmetic/BurnerConfig.h` | `FLASH_PROGRAM_CHUNK_SIZE`、`BURNER_TARGET_IWDG_KICK` |
| `Arithmetic/algo/STM32F1xx/STM32F10x_512.c` | 4096 buffer（用户替换） |
| `Arithmetic/algo/STM32F1xx/STM32F10x_1024.c` | 4096 buffer（用户替换；未映射） |
| `N32优化后STM32优化方案.md` | 方案表状态更新 |

---

## 5. 实测备注（128K F103，bin ~106 KB，两路）

| 字段 | 合入前量级 | 合入后量级 | 说明 |
|------|------------|------------|------|
| `InitMs` | ~106 ms | **~85 ms** | S-I3/I4/I6 等；Init 占比小 |
| `EraseMs` | ~3227 ms | ~3208 ms | 主体为片内页擦；S-E2 边际 |
| `ProgMs` | ~4140 ms | ~4140 ms | 主体为片内编程；S-T1 边际 |
| `StageMs` | `0` | **非 0** | S-T3 后可见 SWD 搬运占比 |
| `FinishTime` | ~7476 ms | ~7435 ms | Init+Erase+Prog ≈ 总和；收尾已很短 |
| `BatchTotalMs` | ~7536 ms | ~7485 ms | 两路仅比单路多 ~50 ms |

**结论：** 当前 128K + 满 bin + 无 RDP 场景，瓶颈仍在 **EraseMs + ProgMs（片内 Flash）**；Init/收尾/调度优化已挖较尽。进一步显著提速需 **S-E1 预擦判空** 或产线预擦。

---

## 6. 回退指引

| 现象 | 建议 |
|------|------|
| 多路 **最后一路必败**（`FLASH_PROGRAM` / 重试 `READ_FAIL`） | **`BURNER_BATCH_FINISH_ENABLE=0`**（当前默认） |
| 烧录失败率上升 | 先关 `BURNER_ERASE_SCHED_MERGE`、`BURNER_LITE_AUTORUN` |
| 目标不跑程序 / 绿灯异常 | `BURNER_LITE_AUTORUN=0` |
| 连续重烧异常 | `BURNER_SESSION_CACHE_PERSIST=0` 或 `BURNER_SKIP_UNINIT_ON_AUTORUN=0` |
| 目标有 IWDG 且编程中断 | `BURNER_TARGET_IWDG_KICK=1` |
| Fast Path algo 异常 | 关 S-I2：清除 algo cache 逻辑或换板 full init |

---

## 7. 变更日志

| 日期 | 内容 |
|------|------|
| 2026-07-02 | 初版：汇总 S-I1/I2/I3/I4/I5/I6、S-P0-1、S-P1-1 blob、S-E2、S-F1/F2、S-T1、S-T3 |
| 2026-07-02 | 补充 128K 两路实测表；宏开关与文件清单 |
| 2026-07-03 | **S-F0**：`BURNER_BATCH_FINISH_ENABLE` **1→0**；修复多路最后一路必败（`BATCH_WAIT` + 交错调度）；三路/四路烧录验证通过 |

---

*维护说明：新项合入后更新 §1 总览、§3 分项、§7 日志，并同步 [`N32优化后STM32优化方案.md`](N32优化后STM32优化方案.md) §12。*
