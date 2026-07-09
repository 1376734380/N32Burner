# N32 芯片 CRC 校验改动记录

> 适用：N32WB03x、128 KB bin、`verify=1`、多路交错烧录（`BURNER_INTERLEAVE_ENABLE=1`）  
> 参考 bin：`LedBlink.bin`（131072 B，`flashAddr=0x01000000`）

---

## 1. 目标与背景

### 1.1 需求

- 开启 `verify=1` 时，N32 校验过慢（128 KB：不开 ~4 s，旧 memcmp 全量读回额外 ~9 s）。
- 目标：对齐 STM32 `target_flash_verify` 思路，在目标侧或等效路径完成 CRC，缩短校验时间。
- 约束：校验块 **1024 B**（`CONFIG_BUFFER_SIZE`）；不改 U 盘导入逻辑（`BurnerConfig.c` 预存 CRC 表仍保留，N32 并行路径改为现场从 `FileAddress` 算期望 CRC）。

### 1.2 STM32 参考（简要）

| 项 | STM32 |
|----|--------|
| 期望 CRC 来源 | U 盘导入时按 1024 B 写入 `SPI_FLASH_VERIFY_ADDRESS` |
| 校验执行 | 片内 verify 算法（`blob->verify`） |
| 成功条件 | `R0 == addr + size` |

### 1.3 已确认设计（D1–D8）

| 项 | 决定 |
|----|------|
| D1 | 校验块 1024 B |
| D2 | 期望 CRC 写入目标 `0x20000400`（片内 blob 方案阶段；现 Host 方案不再写该地址） |
| D3 | 成功返回 `addr + len` |
| D4 | 失败返回 0 |
| D5 | verify/CRC blob @ `0x20000000`（片内 blob 方案，已弃用） |
| D6 | QFlash 读长按 4 对齐，CRC 只算 `rw_cnt` |
| D7 | 不保留 memcmp 后备 |
| D8 | 不改 `BurnerConfig.c` / STM32 路径 |

---

## 2. 最终实现（当前合入）

### 2.1 流程（每 1024 B 一块）

```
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

### 2.2 CRC 算法

与 `Arithmetic/crc.c` 中 `CRC32_Update(0, buf, len)` 一致：

- 反射多项式 `0xEDB88320`
- 内部初值 `0xFFFFFFFF`，结果再 `^ 0xFFFFFFFF`

### 2.3 涉及文件

| 文件 | 变更要点 |
|------|----------|
| `Arithmetic/N32WB03x/N32WB03x_flash.c` | `n32wb03x_verify_launch/poll`；每口 `s_n32_verify[port]`；Host CRC 比对 |
| `Arithmetic/N32WB03x/N32WB03x_flash.h` | verify API 增加 `port`、`host_buf` |
| `Arithmetic/N32WB03x/N32WB03x.h` | `VERIFY_ALGO_ADDR`、`EXPECTED_CRC_ADDR`（blob 方案遗留定义） |
| `Arithmetic/N32WB03x/n32wb03x_crc_blob.c` | 片内 CRC 例程（init 仍下载，**校验路径未使用**） |
| `Arithmetic/N32WB03x/tools/gen_n32_crc_blob.py` | blob 生成脚本 |
| `Task/Task_Burner.c` | N32 `BR_STEP_VERIFY_*`；期望 CRC 从 `FileAddress+FinishSize` 计算；传入 `port` |
| `Arithmetic/N32WB03x/N32WB03x_Program.c` | 顺序路径同样改为 Host CRC + 每口 context |
| `Project/Project.ewp` | 加入 `n32wb03x_crc_blob.c` |

### 2.4 API

```c
int8_t n32wb03x_verify_launch(uint8_t port, uint32_t addr, uint32_t len,
                              uint32_t expected_crc, uint8_t *host_buf);
swd_syscall_state_t n32wb03x_verify_poll(uint8_t port, int32_t *result);
```

---

## 3. 片内 CRC blob 方案（已放弃）

曾实现两阶段：QFlash Read → 片内 Thumb CRC 例程 @ `0x20000000`。因 SRAM 布局与 SWD  syscall 机制问题未用于量产路径。

| 地址 | 用途 |
|------|------|
| `0x20000000` | CRC blob（60 B） |
| `0x20000400` | 期望 CRC |
| `0x20001000` | QFlash 算法 |
| `0x20001400` | DATA_BUF |

**放弃原因：**

1. QFlash 读/写算法运行时会占用 `0x20000000`～`0x20001000` 区域，**覆盖 CRC blob 与期望 CRC**。
2. 读完成后即使重下 blob，片内例程 `pop {pc}` 返回未稳定触发 `bkpt`，`verify_poll` 永久 RUNNING。
3. 改为 `bkpt #0` 返回后，仍因 SRAM 冲突与多路 global context 等问题不稳定。

---

## 4. 问题、现象与解决方案

### 4.1 编译错误

| 错误 | 位置 | 原因 | 解决 |
|------|------|------|------|
| **Pe070** incomplete type | `N32WB03x_flash.c` `sizeof(n32wb03x_crc_bin)` | blob 在头文件中为不完整类型 | 使用宏 `N32WB03X_CRC_BIN_SIZE 60U` |
| **Pe020** undefined | `N32WB03X_RDID_BIN_SIZE` | 改 header 时误删 | 恢复 `#define N32WB03X_RDID_BIN_SIZE 160U` |
| **Pe059** `#if sizeof(...)` | `n32wb03x_crc_blob.c` | IAR 预处理器不支持 `sizeof` | 改为 `typedef char check[(sizeof==SIZE)?1:-1]` |

### 4.2 运行错误 — 卡住（VerifyMs=0，RUNNING）

| 现象 | 原因 | 解决 |
|------|------|------|
| 编程完成，校验不结束，`VerifyMs=0` | 片内 CRC 用 `pop {pc}` 返回，未触发 `S_HALT` | blob 改为 `movs r0,#1/0` + `bkpt #0`（后整方案弃用） |

### 4.3 运行错误 — 立即 `BURNER_ERROR_N32_VERIFY`（单路）

| 现象 | 原因 | 解决 |
|------|------|------|
| `ErrCnt` 增至 3，`FinishSize=0` | blob 在 QFlash Read **之前**下载，读算法覆盖 `0x20000000` | 曾改为 read 完成后重下 blob + 期望 CRC；仍不稳定 |
| 同上 | 期望 CRC 来自 `SPI_FLASH_VERIFY_ADDRESS` 可能过期 | 改为从 `FileAddress` 现场计算 |
| 最终 | 片内 CRC 路径不可靠 | **改为 Host CRC**：QFlash Read + SWD 读回 DATA_BUF + `CRC32_Update` |

### 4.4 链接错误 Lp011（RAM 溢出）

| 现象 | 原因 | 解决 |
|------|------|------|
| RAM 缺 ~800 B | 新增 `static s_n32_verify_buf[1024]` | 删除静态缓冲，复用 `ctrl->Buffer` 传入 `verify_launch` |

### 4.5 运行错误 — 多路立即 `N32_VERIFY`（单路正常）

| 现象 | 原因 | 解决 |
|------|------|------|
| 双路/三路每路 `ErrCnt=3`，单路通过 | **`s_n32_verify` 全局单例**，口 B launch 覆盖口 A 的 `host_buf`/期望 CRC | 改为 `s_n32_verify[SWDS_PORT_COUNT]`，API 增加 `port` |

---

## 5. 正确性验证（LedBlink.bin）

### 5.1 正测 C — 期望 CRC（bin 第一块）

**断点：** `Task_Burner.c` 第 1598 行之后，`FinishSize==0`。

| 项 | 值 |
|----|-----|
| `rw_cnt` | 1024 |
| `expected_crc` | `954992940` = **`0x38EC092C`** |
| PC 对 `bin/LedBlink.bin` 前 1024 B 计算 | **`0x38EC092C`** |
| `Buffer[0]` | `0x38`（与 bin 首字节一致） |

### 5.2 第二断点 — Flash 读回 CRC

**断点：** `N32WB03x_flash.c` 第 324 行之后（`computed = CRC32_Update(...)`）。

| 项 | 值 |
|----|-----|
| `computed` | **`954992940` = `0x38EC092C`** |
| `s_n32_verify[0].expected_crc` | 同为 **`0x38EC092C`**（Watch 局部 `expected_crc` 此处不可见属正常） |
| `Buffer` 首 4 字节 | `38 08 00 20`（与 bin 向量表一致） |

**结论：**

1. **期望 CRC 算法正确**（SPI bin 与 `CRC32_Update` 一致）。
2. **QFlash 读回 + SWD 搬回 + 再算 CRC 正确**（读回内容与 bin 第一块一致）。
3. **`computed == expected_crc` 时比较通过**，该块校验有效。

### 5.3 负测建议（工程未内置 verifyOnly）

| 方法 | 操作 | 预期 |
|------|------|------|
| 改 Flash 1 字节后再校验 | SWD 改目标区后手动调 verify API | `N32_VERIFY` |
| 改期望 CRC | 调试时 `expected_crc ^= 0x12345678` | 失败 |

当前 **不支持** config 跳过烧录只校验；负测需调试器或临时改代码。

### 5.4 勿混淆的 CRC

| 变量 | 示例 | 含义 |
|------|------|------|
| `expected_crc` / 块 CRC | `0x38EC092C` | 1024 B bin 块 CRC |
| `BurnerConfigInfo.CRC32` | `0x2A3D6DD1` | **config.json** 文件 CRC |
| `SPI_FLASH_VERIFY_ADDRESS` | 导入时写入 | STM32 / 旧路径；N32 并行路径**不读** |

---

## 6. 性能现象（实测摘要）

| 模式 | 每路 VerifyMs（约） | BatchTotalMs（约） | 说明 |
|------|---------------------|-------------------|------|
| 单路 128 KB | ~2300 ms | ~5300 ms | 基准 |
| 双路 | ~5000 ms / 路 | ~8100 ms | 每路 VerifyMs 含等 SWD 时间 |
| 三路 | ~7500 ms / 路 | ~11600 ms | Host SWD 读回 DATA_BUF 串行 |

- 擦除/编程在片内**并行**，总时间不会随路数线性翻倍。
- 校验 Host 侧 SWD 读回（1024 B/块 × 128 块 × 路数）为瓶颈；多路时每路 `VerifyMs` 接近整批校验窗口属**正常现象**。

---

## 7. 后续可选优化

| 方向 | 说明 |
|------|------|
| 片内 CRC | 将 verify 例程放到 QFlash 不覆盖的高地址（如 `DATA_BUF+4096` 以上），读完成后单 syscall 算 CRC，可减 SWD 读回 |
| 增大校验块 | 4096 B 曾遇 MEM-AP 1 KB 边界问题，需重新验证 |
| `verifyOnly` 配置 | 便于产线负测与已烧录品复检 |
| 恢复使用 `SPI_FLASH_VERIFY_ADDRESS` | 与 STM32 统一数据源，需保证 U 盘导入后表与 bin 同步 |

---

## 8. 相关文档

- `N32芯片4096校验块失败总结.md` — 4096 memcmp 方案历史  
- `N32优化后STM32优化方案.md` — S-T2 / 片内 CRC 规划  
- `N32WB03x_烧录器烧录功能实现说明.md` — 总体烧录流程（部分描述仍为旧 memcmp，以本文为准）

---

## 9. 变更时间线（摘要）

1. 片内 CRC blob 两阶段实现 → 编译错误修复（Pe070/Pe020/Pe059）  
2. 校验卡住 → blob 改 `bkpt #0` 返回  
3. 立即 N32_VERIFY → 读完成后重下 blob；仍失败  
4. 改为 Host CRC + 从 `FileAddress` 算期望 CRC → 单路通过  
5. RAM 溢出 → 复用 `ctrl->Buffer`  
6. 多路 N32_VERIFY → 每口 `s_n32_verify[port]`  
7. 正测 C + 第二断点 `computed=0x38EC092C` → **算法与读回路径确认正确**

---

*文档版本：与 2026-07 联调结果同步。*
