# N32 系列 CRC 进一步优化方案

> 适用：N32WB03x、`verify=1`、多路交错烧录（`BURNER_INTERLEAVE_ENABLE=1`）  
> 前置：Host CRC 校验方案已合入并通过正测（见 [`N32芯片CRC校验改动记录.md`](N32芯片CRC校验改动记录.md)）  
> 文档版本：1.1  
> 记录日期：2026-07-06（v1.1 更新：2026-07-07）

---

## 1. 当前实现与瓶颈（基线）

### 1.1 已实现流程（每 1024 B 一块）

```text
1. Host 从 SPI 程序区读 bin → ctrl->Buffer
2. expected_crc = CRC32_Update(0, Buffer, rw_cnt)
3. n32wb03x_verify_launch(port, n32_addr, rw_cnt, expected_crc, Buffer)
      └─ QFlash Read：目标 Flash → 片内 DATA_BUF（0x20001400）
4. n32wb03x_verify_poll(port, &result)
      └─ read_poll 等待 QFlash 完成
      └─ SWD 读回 DATA_BUF → Buffer（覆盖原 bin 副本）
      └─ computed = CRC32_Update(0, Buffer, len)
      └─ computed == expected_crc → 成功，result = addr + len
```

128 KB 共 **128 块**；全部通过则 `FinishRate=1000`，`Error=NONE`。

### 1.2 关键代码锚点

| 模块 | 文件 | 说明 |
|------|------|------|
| verify API | `Arithmetic/N32WB03x/N32WB03x_flash.c` | `n32wb03x_verify_launch/poll`；每口 `s_n32_verify[port]` |
| 并行路径 | `Task/Task_Burner.c` | `BR_STEP_VERIFY_SPI/LAUNCH/POLL`（N32 分支） |
| 顺序路径 | `Arithmetic/N32WB03x/N32WB03x_Program.c` | 非交错烧录校验循环 |
| CRC 算法 | `Arithmetic/crc.c` | `CRC32_Update(0, buf, len)`，多项式 `0xEDB88320` |
| SRAM 布局 | `Arithmetic/N32WB03x/N32WB03x.h` | `DATA_BUF=0x20001400`，`VERIFY_ALGO_ADDR=0x20000000`（blob 遗留） |
| 片内 CRC 源码 | `Arithmetic/N32WB03x/tools/n32wb03x_verify_src.c` | 未用于量产路径 |
| STM32 参考 | `Arithmetic/SWD/SWD_flash.c` | `target_flash_verify_launch/poll` |

### 1.3 性能基线（128 KB，verify=1）

| 模式 | 每路 VerifyMs（约） | BatchTotalMs（约） | 说明 |
|------|---------------------|-------------------|------|
| 单路 | ~2300 ms | ~5300 ms | 基准 |
| 双路 | ~5000 ms / 路 | ~8100 ms | 每路 VerifyMs 含等 SWD 时间 |
| 三路 | ~7500 ms / 路 | ~11600 ms | Host SWD 读回 DATA_BUF 串行 |

**主要瓶颈**：校验阶段 Host 经 SWD 从目标 `DATA_BUF` 读回数据（128 块 × 1024 B），多路共享单 SWD 引擎导致串行等待。

### 1.4 与 STM32 对比

| 项 | STM32 | N32（当前） |
|----|--------|-------------|
| 期望 CRC 来源 | U 盘导入时写入 `SPI_FLASH_VERIFY_ADDRESS` | SPI 程序区 bin **现场计算** |
| 校验执行 | 片内 verify 算法（`blob->verify`） | Host `CRC32_Update` |
| Host SWD 读 Flash/ SRAM | 否（仅 poll syscall） | **是**（每块 1024 B 读回） |
| 校验块 | 1024 B | 1024 B |
| 成功条件 | `R0 == addr + size` | `result == addr + len` |

---

## 2. 方案总览

| 编号 | 方案 | 类型 | 预期收益 | 难度 | 推荐度 |
|------|------|------|----------|------|--------|
| **N-V1** | 片内 CRC（修复 SRAM 布局） | 性能 | ★★★★★ | 高 | ★★★★★ |
| **N-V2** | 校验块对齐 4096 B | 性能 | ★★★ | 低 | ★★★★ |
| **N-V3** | 复用编程 Buffer，省 SPI 重读 | 性能 | ★★ | 低 | ★★★★ |
| **N-V4** | 读 SPI 预存 CRC 表 | 性能/一致 | ★ | 低 | ★★★ |
| **N-V5** | 增量 CRC（全文件一次 CRC） | 性能/语义 | ★★★ | 中 | ★★★ |
| **N-V6** | SWD 读回优化（A-1R 等） | 性能 | ★★ | 低 | ★★★ |
| **N-V7** | 编程后即时校验（Write-Verify） | 性能/流程 | ★★ | 中 | ★★ |
| **N-V8** | `verifyOnly` 复检模式 | 功能 | — | 低 | ★★★ |
| **N-V9** | 失败定位（块号/地址） | 可维护 | — | 低 | ★★★ |
| **N-V10** | 与 N32 Bootsetting CRC 对齐 | 正确性 | — | 中 | ★★ |
| **N-V11** | 可配置校验强度 | 产线 | — | 低 | ★★ |
| **N-V12** | 关闭 verify / 按芯片默认 | 产线 | ★★★★ | 极低 | ★★（策略） |

---

## 3. 性能优化方案（核心）

### N-V1：片内 CRC（重审 blob 方案）★★★★★

**思路**：QFlash Read 完成后，在目标 Cortex-M0 上计算 CRC，Host 仅 poll syscall 或读 4 字节结果，对齐 STM32 `target_flash_verify` 行为。

**曾失败原因**（详见 [`N32芯片CRC校验改动记录.md`](N32芯片CRC校验改动记录.md) §3）：

1. CRC blob 放在 `0x20000000`，QFlash 读/写算法运行时会占用 `0x20000000`～`0x20001000`，**覆盖 blob 与期望 CRC**。
2. 片内例程 `pop {pc}` 返回未稳定触发 `S_HALT`，`verify_poll` 永久 RUNNING。
3. 改为 `bkpt #0` 返回后，仍因 SRAM 冲突与多路 global context 等问题不稳定。
4. 最终改为 **Host CRC** 方案合入量产路径。

**改进子方案**：

| 子方案 | 做法 |
|--------|------|
| **V1-A** | 将 verify 例程放到 QFlash **不覆盖**的高地址（如 `DATA_BUF + 4096` 以上，或 `0x2000A000` 附近栈顶以下） |
| **V1-B** | QFlash Read 完成后再下载 verify blob + 期望 CRC（曾试过，需与 syscall 时序严格配合） |
| **V1-C** | 将 CRC 逻辑嵌入 QFlash 算法尾部（一次下载，读 + 算 CRC 同进程） |
| **V1-D** | 用 `bkpt #0` 返回；片内写结果到固定地址，Host 只 SWD 读 4 B |

**预期收益**：单路 VerifyMs 可从 ~2300 ms 降至 **~500～800 ms**（去掉 128×1024 B SWD 读回）。

**风险**：SRAM 布局、多路并发、syscall 返回时序需充分回归。

**已有基础**：

- `Arithmetic/N32WB03x/tools/n32wb03x_verify_src.c`
- `Arithmetic/N32WB03x/n32wb03x_crc_blob.c`
- `Arithmetic/N32WB03x/tools/gen_n32_crc_blob.py`
- `n32wb03x_qflash_init_write_crc()` 仍在 init 时下载 blob（校验路径未使用）

**涉及文件（预估）**：`N32WB03x_flash.c`、`N32WB03x.h`、`n32wb03x_crc_blob.c`、blob 生成脚本。

---

### N-V2：校验块对齐 4096 B ★★★★

> **完整技术说明见 [附录 A：N-V2 校验块对齐 4096 B 详细方案](#附录-an-v2-校验块对齐-4096-b-详细方案)**（含失败根因、修复、回退与再启用步骤）。  
> 原始联调记录：[`N32芯片4096校验块失败总结.md`](N32芯片4096校验块失败总结.md)

**一句话**：把 QFlash **read launch** 从 1024 B 提到 4096 B，与 N32 **编程块**对齐；Host 侧 SWD 搬运与 SPI 仍按 1024 B 分段——**二者不可混为一谈**。

**历史结论（重要）**：

| 阶段 | 结果 | 说明 |
|------|------|------|
| S-T2 初版（2026-07） | ❌ 全路 `BURNER_ERROR_N32_VERIFY` | 根因：**一次性 SWD 读 4096 B DATA_BUF**，违反 MEM-AP 1 KB 边界 |
| 分段读修复后 | ✅ Watch 成功 | `FinishTime` ~6493 ms（128 KB verify=1），较优化前 ~9575 ms 降约 **3 s** |
| 用户决策回退 | 校验恢复 1024 launch | 非技术失败；降低未知风险、与历史行为一致 |

**预期收益**：VerifyMs / FinishTime 约减 **2～3 s**（128 KB）；**不减少** SWD 读回总字节数（仍为 128 KB）。

**再启用风险**：低（修复方案已验证；当前 Host CRC 路径与旧 memcmp 路径共用同一 `read_data_buf`）。

**涉及文件**：`BurnerConfig.h`、`Task_Burner.c`、`N32WB03x_Program.c`、`N32WB03x_flash.c`（`read_data_buf` 已存在，勿删）。

---

### N-V3：复用编程 Buffer，避免 SPI 重复读 ★★★★

**现状**：每块校验都从 `FileAddress + FinishSize` 再读 SPI 并计算 `expected_crc`。

**改进**：

- 若 `ctrl->Buffer` 仍保留**刚写入的同一块 bin**（编程 → 校验连续），可直接用 Buffer 算 CRC，**跳过 SPI 读**。
- 或在编程阶段对 Buffer 增量累计 `CRC32_Update`，校验阶段复用。

**预期收益**：每块省 1 次 SPI 读（约 1～2 ms/块），128 块约 **100～200 ms**；多路时收益更明显。

**风险**：极低；需保证 Buffer 未被其他口或其他步骤覆盖。

**涉及文件（预估）**：`Task_Burner.c`（`BR_STEP_VERIFY_SPI` N32 分支）、`N32WB03x_Program.c`。

---

### N-V4：使用 `SPI_FLASH_VERIFY_ADDRESS` 预存 CRC 表 ★★★

**思路**：与 STM32 一致，U 盘导入时已按 1024 B 块写入 CRC 表（`FlashLayout.h` → `SPI_FLASH_VERIFY_ADDRESS = 0x00021000`）；校验时读 4 字节期望 CRC，不再现场计算。

**优点**：

- 与 STM32 数据源统一。
- 省 Host 侧 `CRC32_Update` 计算。

**缺点**：

- 需保证导入后表与 bin **同步**（改 bin 未重导会误报）。
- 当前 N32 路径故意改为从 `FileAddress` 现场算，是为避免表过期（见改动记录 §4.3）。

**适用场景**：产线固定 bin、导入流程可靠时。

**涉及文件（预估）**：`Task_Burner.c`（N32 verify 分支改为读 `SPI_FLASH_VERIFY_ADDRESS`）、可选恢复与 STM32 相同的地址计算公式。

---

### N-V5：全文件增量 CRC（语义变化） ★★★

**现状**：每块独立 `CRC32_Update(0, buf, 1024)`，128 个块 CRC 各自独立。

**改进**：

- 全文件一个 CRC：`crc = CRC32_Update(crc, buf, len)` 链式累计。
- 校验阶段同样链式累计，最后比对整个文件 CRC。

**优点**：

- 块数可合并（如 4096 B 一块仍只维护一个 running CRC）。
- 语义更接近「整文件校验」。

**缺点**：

- 与 STM32 按块 CRC **不一致**（若需跨平台统一需改 STM32 或 config 约定）。
- 失败时只能知道「整文件不对」，定位需额外设计（可结合 N-V9）。

**涉及文件（预估）**：`Task_Burner.c`、`N32WB03x_Program.c`、`crc.c`（可选暴露 running CRC API）。

---

### N-V6：SWD 读回路径优化 ★★★

**思路**：校验瓶颈在 `n32wb03x_read_data_buf()` → `swd_read_memory()`。

**可选措施**：

- 确认 **A-1R SWD 块读快路径** 在校验路径已启用（见 [`N32优化后STM32优化方案.md`](N32优化后STM32优化方案.md)）。
- 在稳定前提下提高单线 SWD 时钟。
- 多路交错时减少 `SwdsPort_Select` 切换次数，合并同口连续操作。

**预期收益**：边际收益，VerifyMs 约 **10～20%**。

**涉及文件（预估）**：`Arithmetic/SWD/SWD_host.c`、`N32WB03x_flash.c`。

---

### N-V7：编程后立即校验（Write-Verify 融合） ★★

**思路**：每写完 4096 B 编程块，**不等到全片写完**，立刻对该块做 verify。

**优点**：

- Buffer 仍热，可配合 N-V3 复用，省 SPI 读。
- 失败更早发现，减少无效编程时间。

**缺点**：

- 状态机改动较大（编程/校验步骤交织）。
- 多路交错下调度更复杂。

**涉及文件（预估）**：`Task_Burner.c`（重构 PROG/VERIFY 步骤顺序）。

---

## 4. 功能与产线方案

### N-V8：`verifyOnly` 复检模式 ★★★

**需求**：跳过擦写，只对已烧录目标做 CRC 校验（负测、返工复检）。

**实现要点**：

- `config.json` 增加 `"verifyOnly": 1`（或等价配置项）。
- 状态机从 `BR_STEP_VERIFY_SPI` 入口，跳过 ERASE/PROG。
- 需保证 QFlash init / algo 仍可用。

**当前状态**：工程**不支持** verifyOnly；负测需调试器手动调 API 或临时改代码（见改动记录 §5.3）。

**涉及文件（预估）**：`BurnerConfig.c/h`、`Task_Burner.c`。

---

### N-V9：失败定位增强 ★★★

**现状**：失败仅上报 `BURNER_ERROR_N32_VERIFY`，无块级细节。

**改进**：

- 记录失败块索引、`FinishSize`、期望 CRC、实际 CRC。
- 可选写入 `ErrorList` 或串口日志。

**适用**：产线排查、负测验证、与 N-V5 整文件 CRC 配合时尤其有用。

**涉及文件（预估）**：`Task_Burner.c`、`Task_Burner.h`（`Burner_Error_t` / 错误记录结构）。

---

### N-V10：与 N32 SDK Bootsetting CRC 对齐 ★★

N32 官方布局含 `Bootsetting.app1.crc` 等字段（见 `N32WB03x.h` → `N32WB03x_Bootsetting_t`）。

**思路**：

- 烧录完成后可选更新 Bootsetting 区 CRC 字段。
- 或校验范围限定为 APP 区（如 `0x01004000` / APP1）。

**适用**：与 N32 OTA/DFU 生态一致；非通用离线烧录必需项。

**涉及文件（预估）**：新增 Bootsetting 读写模块、`Task_Burner.c` 收尾阶段。

---

### N-V11：可配置校验强度 ★★

| 级别 | 行为 |
|------|------|
| 0 | 关闭 verify |
| 1 | 抽样校验（如每 4 块验 1 块） |
| 2 | 全量 CRC（当前默认） |

**适用**：量产提速 vs 可靠性权衡；可通过 config 或编译宏控制。

**涉及文件（预估）**：`BurnerConfig.c/h`、`Task_Burner.c`。

---

### N-V12：产线策略 — 关闭 verify ★★

N32 无 STM32 式片内 verify 时，**verify=1 代价最高**（约 2.3 s/路/128 KB，多路更慢）。

**策略建议**：

- 量产：首件 / 换 bin 时 `verify=1`；稳产后 `verify=0`。
- 依赖编程阶段错误检测或抽检代替全量校验。

**实现成本**：极低（config 已有 `verify` 字段）；属流程策略而非代码改动。

---

## 5. 架构对比（选型参考）

```text
                    期望 CRC 来源          校验执行位置        Host SWD 读数据量
─────────────────────────────────────────────────────────────────────────────
当前 N32            SPI bin 现场算         Host CRC32          128×1024 B
STM32               SPI 预存表             片内 verify         0（仅 poll）
N-V1 片内 CRC       SPI bin 或预存表       片内 CRC            0 或 4 B
N-V2 4096 块        同左                   Host CRC32          32×4096 B（仍分段读）
N-V4 预存表         SPI_VERIFY 区          Host 或片内         同左或更少
N-V5 增量 CRC       链式累计               Host 链式 CRC       同当前或更少
```

---

## 6. 推荐实施顺序

### 6.1 目标：VerifyMs 明显下降

```text
1. N-V2（4096 校验块）     — 低风险，已有成功记录，约 2～3 s
2. N-V3（复用 Buffer）     — 改动小，叠加收益
3. N-V1（片内 CRC）        — 最大收益，需专门联调 SRAM/syscall
4. N-V8（verifyOnly）      — 便于负测与产线复检
5. N-V9（失败定位）        — 提升可维护性
```

### 6.2 目标：与 STM32 行为完全对齐

```text
N-V4（SPI 预存表）+ N-V1（片内 verify syscall）
```

### 6.3 目标：快速上线、接受现状

```text
N-V12（产线 verify=0）+ 首件全量 verify
```

---

## 7. 不建议再做的方向

| 方向 | 原因 |
|------|------|
| 全量 memcmp 读回 | 比 CRC 更慢，已废弃 |
| 一次 SWD 读/写 4096 B（跨 1 KB 边界） | MEM-AP TAR 自增约束，会稳定复现假失败（见 4096 总结 §3） |
| blob @ `0x20000000` 不改布局 | QFlash 算法会覆盖，已证实不可用 |
| 改 U 盘导入逻辑（D8） | 与 STM32 共用 `BurnerConfig.c`，影响面大 |
| 恢复片内 CRC 但不解决 SRAM 冲突 | 会复现立即 `N32_VERIFY` 或永久 RUNNING |

---

## 8. 关键技术约束（实施时必读）

### 8.1 MEM-AP 1 KB 边界（A-3）

> 与 4096 校验块强相关，完整说明见 [附录 A.5](#a5-第一次失败根因与现象)、[附录 A.3](#a3-核心设计两层分块必须理解)。

> ARM ADIv5：MEM-AP 的 TAR 自增只保证 **1 KB（低 10 位）边界内**可靠；跨 1 KB 不重设 TAR 行为未定义。

- QFlash launch 可以一次 4096（片内算法负责）。
- Host 经 SWD 读写目标 SRAM（含 `DATA_BUF`）**须按 1024 B 分段**。
- 实现：`n32wb03x_read_data_buf()`（`N32WB03x_flash.c`）。
- **S-T2 初版失败即因违反本条**；修复后 4096 launch 方案已验证可行（见附录 A.7）。

### 8.2 SRAM 布局（N-V1 相关）

| 地址 | 用途 | 备注 |
|------|------|------|
| `0x20000000` | CRC blob（遗留） | QFlash 算法运行时会覆盖 |
| `0x20000400` | 期望 CRC | 同上 |
| `0x20000800` | RDID 算法 | |
| `0x20000F00` | BKPT stub | |
| `0x20001000` | QFlash 算法 | ~0x324 B |
| `0x20001400` | DATA_BUF | 读/写/校验数据区 |
| `0x2000B800` | STACK_TOP | |

### 8.3 CRC 算法一致性

与 `Arithmetic/crc.c` 一致：

- 反射多项式 `0xEDB88320`
- 内部初值 `0xFFFFFFFF`，结果再 `^ 0xFFFFFFFF`
- 每块独立 CRC 时使用 `CRC32_Update(0, buf, len)`

### 8.4 多路并发

- 每口独立 verify context：`s_n32_verify[SWDS_PORT_COUNT]`（已实现）。
- 任何新方案须保持 **per-port** 上下文，避免 global 单例覆盖。

---

## 附录 A：N-V2 校验块对齐 4096 B 详细方案

本附录专门记录 **S-T2 / N-V2**（N32 verify 块与编程块对齐 4096 B）的完整背景、设计、失败与修复、联调数据、回退内容，以及在 **当前 Host CRC 方案** 下再次启用的实施要点。  
原始过程文档：[`N32芯片4096校验块失败总结.md`](N32芯片4096校验块失败总结.md)。

---

### A.1 问题背景：编程与校验块大小不对称

N32 编程路径在 2026-06 已对齐 **4096 B**（方案 A，与 STM32 `Burner_Stm32ProgramBlock` 同构）：

| 阶段 | launch 块大小 | Host SWD 分段 | 128 KB 次数 |
|------|---------------|---------------|-------------|
| **编程** | **4096 B** | 4×1024 写 DATA_BUF | **32** 次 QFlash launch |
| **校验（当前）** | **1024 B** | 1×1024 读 DATA_BUF | **128** 次 QFlash launch |

编程实现见 `Task_Burner.c` → `Burner_N32ProgramBlock()`：

```text
while (offset < rw_cnt) {          // rw_cnt 通常为 4096
    SPI_FLASH_Read(..., 1024);     // 从 SPI 读 1024 B → ctrl->Buffer
    n32wb03x_write_prepare_staged(offset, Buffer, stage_len);  // SWD 写 DATA_BUF+offset
    offset += 1024;
}
n32wb03x_write_launch(target_addr, align_up(rw_cnt, 4));       // 一次 QFlash Write launch
```

校验路径（当前 Host CRC）在 `BR_STEP_VERIFY_SPI` / `N32WB03x_Program.c` 中仍为 **1024 launch**：

```text
SPI_FLASH_Read → expected_crc = CRC32_Update(0, Buffer, 1024)
n32wb03x_verify_launch(..., len=1024, ...)   // 内部 n32wb03x_read_launch
n32wb03x_verify_poll → read_data_buf(Buffer, 1024) → Host CRC 比对
```

**不对称带来的开销**：每块校验多一次 QFlash read syscall（halt → 跑算法 → poll），含换口调度、syscall 固定开销。128 KB 校验比编程多 **96 次** launch（128 − 32）。

---

### A.2 优化目标与非目标

#### 目标

| 项 | 内容 |
|----|------|
| **G1** | QFlash read **launch 粒度** 与编程一致：**4096 B** |
| **G2** | 128 KB verify launch：128 → **32** 次 |
| **G3** | `FinishTime` / `VerifyMs` 在 verify=1 时下降约 **2～3 s** |
| **G4** | 不改变校验语义：仍逐块比对 Flash 与 bin（当时 memcmp，现 Host CRC） |

#### 非目标（4096 做不到的事）

| 项 | 说明 |
|----|------|
| **NG1** | **不能** 减少 Host SWD 从 DATA_BUF 读回的总数据量（128 KB 仍要读满） |
| **NG2** | **不能** 一次 SWD 读/写 4096 B（MEM-AP 1 KB 边界，见 A.5） |
| **NG3** | **不能** 替代片内 CRC（N-V1）；launch 减少后 SWD 读回仍是 verify 主瓶颈 |
| **NG4** | **不修改** N32 编程 4096 路径（仅动 verify 侧 launch 粒度） |

---

### A.3 核心设计：两层分块（必须理解）

4096 校验方案的关键是 **launch 层** 与 **搬运层** 分离：

```text
┌─────────────────────────────────────────────────────────────────┐
│  Launch 层（片内 QFlash 算法）     │  4096 B / 次                  │
│  ─────────────────────────────────────────────────────────────  │
│  搬运层（Host SWD ↔ DATA_BUF）    │  1024 B / 次（MEM-AP 约束）   │
│  ─────────────────────────────────────────────────────────────  │
│  数据源层（SPI / 期望 CRC）       │  1024 B / 次（CONFIG_BUFFER） │
└─────────────────────────────────────────────────────────────────┘
```

**类比**：编程已是「4096 launch + 4×1024 SWD 写」；校验应对称为「4096 launch + 4×1024 SWD 读 + 4×1024 SPI/CRC」。

DATA_BUF 布局（`N32WB03x.h`）：

| 地址 | 大小 | 用途 |
|------|------|------|
| `0x20001400` | 4096 B | 单块 verify 读回区（launch 4096 时占满） |
| `0x20001400`～`0x200023FF` | — | 跨 4 个 1 KB MEM-AP 窗口 |

---

### A.4 流程对比（128 KB bin）

#### A.4.1 当前 1024 B 校验（128 次 launch）

```text
对 FinishSize = 0, 1024, 2048, ... （共 128 轮）：
  1. SPI_FLASH_Read(Buffer, FileAddress + FinishSize, 1024)
  2. expected_crc = CRC32_Update(0, Buffer, 1024)
  3. n32wb03x_verify_launch(port, addr, 1024, expected_crc, Buffer)
       └─ n32wb03x_read_launch(addr, align_up(1024,4))
  4. n32wb03x_verify_poll
       └─ read_poll 等待片内 QFlash Read 完成
       └─ read_data_buf(Buffer, 1024)     // 1 次 SWD 分段读
       └─ CRC32_Update(0, Buffer, 1024) 与 expected_crc 比对
  5. FinishSize += 1024
```

**每轮 SWD 读回**：1024 B（1 段）  
**每轮 QFlash launch**：1 次

#### A.4.2 目标 4096 B 校验（32 次 launch）

```text
对 FinishSize = 0, 4096, 8192, ... （共 32 轮）：
  1. verify_chunk = min(4096, ProgramSize - FinishSize)
  2. 期望 CRC：按 1024 从 SPI 分段读 bin 并计算（见 A.7.2）
       for off = 0; off < verify_chunk; off += 1024:
           SPI_FLASH_Read(Buffer, FileAddress + FinishSize + off, 1024)
           expected_crc[off/1024] = CRC32_Update(0, Buffer, 1024)   // 每 1024 独立 CRC
  3. n32wb03x_verify_launch(port, addr, verify_chunk, ..., verify_buf)
       └─ n32wb03x_read_launch(addr, align_up(verify_chunk, 4))   // ★ 一次读 4096 入 DATA_BUF
  4. n32wb03x_verify_poll（需扩展，见 A.8）或分 4 次子 poll：
       └─ read_data_buf(verify_buf, verify_chunk)   // ★ 4×1024 SWD 分段读，不可一次 4096
       └─ 对每 1024：CRC32_Update(0, verify_buf+off, 1024) 与 expected_crc[i] 比对
  5. FinishSize += verify_chunk
```

**每轮 SWD 读回**：4096 B（**4 段 × 1024**，总量与 1024 方案相同）  
**每轮 QFlash launch**：1 次（**减少 75% 次数**）

#### A.4.3 与编程块对称关系

| 操作 | 编程 `Burner_N32ProgramBlock` | 校验 4096 方案 |
|------|------------------------------|----------------|
| Launch 大小 | 4096 | 4096 |
| Host → DATA_BUF | 4×1024 **写** | — |
| DATA_BUF → Host | — | 4×1024 **读** |
| 片内 syscall | `n32wb03x_write_launch` | `n32wb03x_read_launch` |
| SPI 分段 | 4×1024 读 bin | 4×1024 读 bin（算期望 CRC） |

---

### A.5 第一次失败：根因与现象

#### A.5.1 现象（S-T2 初版合入后）

- 四路并行、`verify=1`、128 KB bin
- **每路均报** `BURNER_ERROR_N32_VERIFY`
- `FinishSize` 停在首块或前几块，无法完成校验
- 编程阶段正常（4096 写路径早已稳定）

#### A.5.2 直接原因

初版 `n32wb03x_read_finish()` 对 `N32WB03X_DATA_BUF` 调用：

```c
swd_read_memory(N32WB03X_DATA_BUF, data, 4096);  // ❌ 错误：跨 4 个 1 KB 边界
```

Host 读到的 `verify_buf` **与片内 QFlash 实际写入 DATA_BUF 的内容不一致** → memcmp/CRC 失败 → 误报 `BURNER_ERROR_N32_VERIFY`。

#### A.5.3 根本原因：MEM-AP 1 KB 边界（A-3 约束）

工程内已在 [`N32多路并行烧录改动记录.md`](N32多路并行烧录改动记录.md) §6 **否决 A-3（单次 TAR 整块写/读）**：

> ARM ADIv5：MEM-AP 的 **TAR 自增只保证 1 KB（地址低 10 位）边界内**；跨 1 KB 不重设 TAR 行为未定义，可能回绕、读错地址。

图示（DATA_BUF 起址 `0x20001400`）：

```text
DATA_BUF + 0x000   ─┬─ 1 KB 窗口 0  ← swd_read_memory 第 1 段（OK）
DATA_BUF + 0x400   ─┤
DATA_BUF + 0x800   ─┤
DATA_BUF + 0xC00   ─┘
DATA_BUF + 0x1000  ─┬─ 1 KB 窗口 1  ← 必须重设 TAR 后再读
        ...          ─┤
DATA_BUF + 0x3000  ─┘─ 1 KB 窗口 3
```

一次性读 4096 B 会跨越 **3 个 1 KB 边界**（窗口 1～3 地址错误），读回数据损坏。

#### A.5.4 为何 QFlash launch 可以 4096，Host SWD 不行？

| 层级 | 谁负责 | 4096 是否可行 |
|------|--------|---------------|
| 片内 QFlash Read 算法 | 目标 M0 固件 | ✅ 算法内部按 Flash 控制器读 4096 到 SRAM |
| Host SWD 读 DATA_BUF | 烧录器 MEM-AP | ❌ 须遵守 1024 分段（与编程写 DATA_BUF 相同） |

**这是 S-T2 最容易踩坑的点**：看到编程能 4096，误以为 SWD 读回也能一次 4096。

---

### A.6 修复方案

#### A.6.1 `n32wb03x_read_data_buf()`（已合入，禁止删除）

文件：`Arithmetic/N32WB03x/N32WB03x_flash.c`

```c
static int8_t n32wb03x_read_data_buf(uint8_t *data, uint32_t len) {
    uint32_t offset = 0U;
    while (offset < len) {
        uint32_t piece = len - offset;
        if (piece > CONFIG_BUFFER_SIZE) {
            piece = CONFIG_BUFFER_SIZE;   // 1024
        }
        if (swd_read_memory(N32WB03X_DATA_BUF + offset, data + offset, piece) != 0) {
            return -1;
        }
        offset += piece;
    }
    return 0;
}
```

- `n32wb03x_read_finish()` → 调用 `read_data_buf`
- `n32wb03x_verify_poll()` → 调用 `read_data_buf(ctx->host_buf, ctx->len)`
- 同步读路径 `n32wb03x_read()` → 每 chunk 后调用 `read_data_buf`

**当前 1024 校验同样依赖此函数**；回退 4096 launch 后仍需要分段读。

#### A.6.2 S-T2 时期上层改动（回退前曾存在）

| 文件 | 改动 |
|------|------|
| `BurnerConfig.h` | `#define BURNER_N32_VERIFY_CHUNK_ALIGN 1` |
| `Task_Burner.c` | `Burner_N32VerifyChunkSize()` → 返回 4096 或尾块 |
| `Task_Burner.c` | `Burner_N32VerifyCompareBlock()` → SPI 4×1024 读 + memcmp |
| `Task_Burner.c` | `verify_buf = pvPortMalloc(4096)`（校验阶段专用） |
| `N32WB03x_Program.c` | 顺序烧录 verify 循环改为 4096 块 |

---

### A.7 修复后联调结果

#### A.7.1 Watch 典型值（128 KB，四路，verify=1）

| 字段 | 值 | 含义 |
|------|-----|------|
| `State` | `BURNER_STATE_FINISH` | 正常结束 |
| `Error` | `BURNER_ERROR_NONE` | 无错误 |
| `ErrCnt` | 0 | 无静默重试 |
| `FinishSize` / `ProgramSize` | 131072 / 131072 | 写满 |
| `FinishRate` | 1000 | 100% |
| `FinishTime` | **~6493 ms** | 含校验 |
| `BatchTotalMs` | **~6544 ms** | 四路整波 |

对比 S-T2 优化前同场景 **~9575 ms**，整波缩短约 **3 s**。

#### A.7.2 声光误判（与校验失败无关）

现场曾反馈：过程中蜂鸣约 **2 s**、蓝灯亮，像失败；Watch 却显示成功。

| 现象 | 实际原因 |
|------|----------|
| 长鸣 ~2 s | 四路依次 `Beep(300)`，全局 `Beep_Timer` 被反复重置叠加 |
| 蓝灯 | `LED_On(RUN)` / `LED_OnOff(RUN)` 进度灯，非 ERR |
| 真失败 | 应为 `Beep(2000)` + ERR 灯 + `Error != NONE` |

**伴随修复**（已保留）：`Burner_WaveEndCheck` / `Burner_FinishBeep` — 整波结束统一蜂鸣一次。  
**判据**：以 `Error`、`ErrCnt`、`FinishRate` 为准，不能以声光时长判断 S-T2 成败。

---

### A.8 回退决策与当前代码状态

#### A.8.1 回退原因（2026-07-03，用户决策）

分段读修复且 Watch 成功后，仍要求回退 4096 校验 launch，恢复 1024 B 粒度：

- 降低未知风险
- 与历史行为、文档基线一致
- **非因修复后仍功能失败**

#### A.8.2 回退 vs 保留

| 项目 | 回退后状态 |
|------|------------|
| `BURNER_N32_VERIFY_CHUNK_ALIGN` | **已删除** |
| 校验 launch 粒度 | **1024 B** |
| `Burner_N32VerifyChunkSize()` | **已删除** |
| `Burner_N32VerifyCompareBlock()` | **已删除**（当时 memcmp 辅助；现 Host CRC 在 flash.c 内完成） |
| `n32wb03x_read_data_buf()` | **保留** ★ |
| 整波统一蜂鸣 | **保留** |
| N32 编程 4096 | **不变** |
| 校验比对方式 | 已由 memcmp 改为 **Host CRC**（2026-07 后续合入） |

#### A.8.3 当前相关宏

| 符号 | 值 | 说明 |
|------|-----|------|
| `N32_PROGRAM_CHUNK_SIZE` | 4096 | 编程 launch |
| `N32WB03X_PROGRAM_CHUNK_SIZE` | 4096 | 与上一致 |
| `CONFIG_BUFFER_SIZE` | 1024 | SWD 分段 / SPI 读块 |
| `n32wb03x_verify_launch` max len | `CONFIG_BUFFER_SIZE` | **当前 API 限制 1024**；再启用 4096 须扩展 |

---

### A.9 再启用实施指南（Host CRC 时代）

以下在 **当前 Host CRC 方案** 基础上再启用 4096 launch，而非恢复旧 memcmp 路径。

#### A.9.1 须修改的模块

| 序号 | 文件 | 改动要点 |
|------|------|----------|
| 1 | `BurnerConfig.h` | 可选：`BURNER_N32_VERIFY_CHUNK_ALIGN 1`；或 `#define N32_VERIFY_CHUNK_SIZE 4096U` |
| 2 | `N32WB03x_flash.h/c` | `n32wb03x_verify_launch` 允许 `len <= 4096`（现限制 `len > CONFIG_BUFFER_SIZE` 会失败） |
| 3 | `N32WB03x_flash.c` | `verify_poll`：读回 `len` 可达 4096 时，`read_data_buf` 自动 4 段；**禁止**改回单次 4096 `swd_read_memory` |
| 4 | `Task_Burner.c` | `BR_STEP_VERIFY_SPI`：N32 分支 `rw_cnt = min(4096, 剩余)`；期望 CRC 按 1024 分段从 SPI 计算 |
| 5 | `N32WB03x_Program.c` | 顺序路径 verify 循环同步 |
| 6 | `Task_Burner.c` | 缓冲：`verify_buf` 4096 malloc，或分 4 次用 `ctrl->Buffer` 读回逐段 CRC（省 RAM） |

#### A.9.2 期望 CRC 的两种实现（4096 launch + 1024 CRC 语义）

当前 CRC 为 **每 1024 B 独立** `CRC32_Update(0, buf, 1024)`（与 STM32 按块 CRC 表一致）。4096 launch 时须保持 **4 个独立 1024 CRC**，而非对 4096 算一个 CRC：

**方案 2a — 4 次 launch 式 CRC（推荐，与现语义一致）**

```text
for (i = 0; i < 4; i++) {
    SPI_FLASH_Read(Buffer, file + FinishSize + i*1024, 1024);
    expected[i] = CRC32_Update(0, Buffer, 1024);
}
n32wb03x_read_launch(addr, 4096);
// poll + read_data_buf(verify_buf, 4096)
for (i = 0; i < 4; i++) {
    computed = CRC32_Update(0, verify_buf + i*1024, 1024);
    if (computed != expected[i]) fail;
}
```

**方案 2b — 扩展 verify API 一次传 4 个 expected**

```c
n32wb03x_verify_launch_ex(port, addr, 4096, expected_crc[4], verify_buf);
```

`verify_poll` 内部分 4 段 CRC 比对，失败时 `result=0`。

#### A.9.3 `n32wb03x_verify_launch` 当前限制（须突破）

```c
// N32WB03x_flash.c 现有检查（节选）
if (... || (len > CONFIG_BUFFER_SIZE) || ...) {
    return -1;
}
```

再启用 4096 须改为例如：

```c
if (len > N32_VERIFY_CHUNK_SIZE) return -1;   // 4096
```

且 `host_buf` 须能容纳 **读回的 4096**（或 poll 内分段读到 1024 临时区逐段比）。

#### A.9.4 尾块处理

`ProgramSize` 非 4096 整数时（如 131072 恰为 32×4096；若 100000 B 则最后一块 < 4096）：

```c
verify_chunk = ProgramSize - FinishSize;
if (verify_chunk > 4096U) verify_chunk = 4096U;
rd_len = align_up(verify_chunk, 4);   // QFlash 读长 4 字节对齐
// CRC / SPI 仍按 min(1024, 剩余) 分段
```

#### A.9.5 与 N-V3 叠加

若编程后立即校验且 Buffer 仍保留刚写入的 4096 bin，可 **跳过 SPI 重读** 算期望 CRC，4096 方案收益更大。见正文 N-V3。

---

### A.10 再启用验证清单

启用 4096 校验 launch 后，**最低验收条件**：

- [ ] `n32wb03x_read_data_buf` / `read_finish` **保持 1024 分段**，代码审查无 `swd_read_memory(..., 4096)`
- [ ] 单路 128 KB LedBlink.bin：`FinishRate==1000`，`Error==NONE`，`VerifyMs` 较 1024 方案下降
- [ ] 四路并行：`BatchTotalMs` 下降，**无**全路 `BURNER_ERROR_N32_VERIFY`
- [ ] 第二断点：`N32WB03x_flash.c` `computed == expected_crc`（首块 1024 仍应为 `0x38EC092C`）
- [ ] 尾块非 4096 整除 bin 抽测（若有）
- [ ] 声光：整波一次短鸣，不以过程蜂鸣判断失败
- [ ] RAM：四路 `verify_buf` 4096 不导致 Lp011；或改用 `ctrl->Buffer` 分段方案

---

### A.11 性能预期与上限

#### A.11.1 4096 能节省什么

| 节省项 | 128 KB 估算 |
|--------|-------------|
| QFlash read launch 次数 | 128 → 32（**−96 次**） |
| syscall halt/poll 固定开销 | 主要收益来源 |
| 多路换口等待 | launch 少，交错调度压力略降 |

#### A.11.2 4096 不能节省什么

| 不变项 | 说明 |
|--------|------|
| SWD 读 DATA_BUF 总量 | 仍 **128 KB**（32×4×1024） |
| SPI 读 bin（算期望 CRC） | 仍 **128 KB**（除非 N-V3 复用 Buffer） |
| Host CRC 计算量 | 仍 128 次 × 1024 B |

因此 VerifyMs 从 ~2300 ms 可能降到 ~1500–1800 ms（经验估计），**无法** 达到片内 CRC（N-V1）的 ~500 ms 量级。  
S-T2 实测整波 ~6493 ms（含编程+校验）vs ~9575 ms，校验段贡献约 **2～3 s**，与理论一致。

---

### A.12 常见误区 FAQ

| 误区 | 正解 |
|------|------|
| 「4096 校验失败了，方案不可行」 | **初版失败**因 SWD 一次读 4096；**修复后已成功**，回退是决策而非技术否决 |
| 「编程 4096 失败所以校验也不能 4096」 | 编程 Host 写 DATA_BUF **一直是 4×1024**；4096 仅指片内 launch |
| 「4096 可以减少 SWD 读回时间」 | **不能**；读回总量不变，仅 launch 次数减少 |
| 「memcmp 改 CRC 后 4096 方案失效」 | **否**；瓶颈在读回是否正确，`read_data_buf` 对 CRC/memcmp 通用 |
| 「可以用 A-3 一次读 4096 提速」 | **禁止**；A-3 已否决，会静默读错 |
| 「2 秒蜂鸣说明校验失败」 | **否**；见 A.7.2，看 Watch `Error`/`ErrCnt` |

---

### A.13 时间线

| 日期 | 事件 | 结果 |
|------|------|------|
| 2026-06 | N32 编程对齐 4096 | 稳定 |
| 2026-07-03 | S-T2 合入 4096 verify launch | 全路 N32_VERIFY |
| 2026-07-03 | 定位 MEM-AP 1 KB 根因 | 单次读 4096 DATA_BUF |
| 2026-07-03 | `read_data_buf` 分段修复 | Watch 成功，~6493 ms |
| 2026-07-03 | 声光误判分析 + 整波统一蜂鸣 | 保留 |
| 2026-07-03 | 用户要求回退 | 校验恢复 1024 launch |
| 2026-07 | Host CRC 方案合入 | 校验比对改为 CRC，launch 仍 1024 |
| 待定 | N-V2 再启用 | 见 A.9～A.10 |

---

## 9. 相关文档

| 文档 | 关系 |
|------|------|
| [`N32芯片CRC校验改动记录.md`](N32芯片CRC校验改动记录.md) | 当前 Host CRC 方案、问题与验证数据 |
| [`N32芯片4096校验块失败总结.md`](N32芯片4096校验块失败总结.md) | S-T2 / N-V2 历史与 MEM-AP 约束 |
| [`N32优化后STM32优化方案.md`](N32优化后STM32优化方案.md) | S-T2、A-1R、片内 CRC 规划 |
| [`N32多路并行烧录改动记录.md`](N32多路并行烧录改动记录.md) | A-3 MEM-AP 1 KB 边界 |
| [`FlashLayout.h`](FlashLayout.h) | `SPI_FLASH_VERIFY_ADDRESS` |

---

## 10. 变更记录

| 日期 | 版本 | 说明 |
|------|------|------|
| 2026-07-06 | 1.0 | 初版：汇总 N-V1～N-V12 优化方案与实施建议 |
| 2026-07-07 | 1.1 | 新增附录 A：N-V2 4096 校验块详细方案（失败根因、修复、再启用指南） |

---

*本文档为规划参考；具体合入以联调结果与 [`N32芯片CRC校验改动记录.md`](N32芯片CRC校验改动记录.md) 为准。*
