# N32WB03x 烧录器 Flash 擦写实现说明

> 本文档记录 **OfflineBurner（STM32F103 烧录器）** 中 **N32WB03x QFlash 底层** 擦/写/读机制与注意事项。  
> **完整 U 盘烧录业务流程**（`N32WB03x_ProgramRun`、config.json、Task_Burner 分支）请参阅：[N32WB03x_烧录器烧录功能实现说明.md](./N32WB03x_烧录器烧录功能实现说明.md)  
> **核心结论：N32 的 Flash 擦/写/读必须走 SDK QFlash RAM 算法，不能像 STM32 那样用 SWD 直接访问 Flash 地址空间。**

**文档版本**：1.1  
**整理日期**：2026-06-08  
**适用工程**：`OfflineBurner-main`（IAR）

---

## 1. 与 STM32 路径的本质区别（必读）

烧录器对 **STM32** 与 **N32WB03x** 使用同一套 SWD 物理链路，但 **Flash 编程模型完全不同**。

| 对比项 | STM32（现有默认流程） | N32WB03x（本实现） |
|--------|----------------------|-------------------|
| 芯片识别 | `DBGMCU_IDCODE`（如 `0xE0042000`） | **SW-DP ID `0x0BB11477`** |
| Flash 类型 | 片内 Flash 控制器 | **外部 QSPI Flash（QFlash）** |
| Flash 基址 | `0x08000000` | **`0x01000000`** |
| 编程方式 | `FlashBlob` + STM32 专用 RAM 算法（`SWD_flash.c`） | **SDK `n32wb03x_qflash.c` 中的 QFlash RAM 算法** |
| 擦除 | `target_flash_erase_sector()` | **`n32wb03x_erase_sector()` → QFlash 偏移 `+0xA1`** |
| 写入 | `target_flash_program_page()` | **`n32wb03x_write()` → QFlash 偏移 `+0x135`** |
| 读回校验 | 算法内 verify 或 SWD 读 Flash | **`n32wb03x_read()` → QFlash 偏移 `+0x09`** |
| 能否 `swd_read_memory(0x010xxxxx)` 读 Flash | STM32 部分场景可以 | **不可以** — 读到的不是真实 QFlash 内容，会导致校验失败 |

### 1.1 SWD 在本实现中的两种用途

```
┌─────────────────────────────────────────────────────────────┐
│  烧录器 F103                                                 │
│  Task_Burner.c → N32WB03x_ProgramRun → N32WB03x_flash.c     │
└───────────────────────────┬─────────────────────────────────┘
                            │ SWD 线
                            ▼
┌─────────────────────────────────────────────────────────────┐
│  N32WB03x 目标芯片                                           │
│                                                              │
│  [用途 A] SWD 读写 SRAM — 合法且必须                          │
│    · 下载 QFlash 算法到 0x20001000                           │
│    · 写待烧录数据到 0x20001400（DATA_BUF）                   │
│    · 从 0x20001400 拷回读结果                                │
│    · 写断点桩 0x20000F00                                     │
│                                                              │
│  [用途 B] swd_flash_syscall_exec — 调用 RAM 中 QFlash 函数   │
│    · Erase / Write / Read 真正操作 QSPI Flash                │
│                                                              │
│  [禁止] swd_read_memory / swd_write_memory 直接访问         │
│         0x01000000 ~ 0x0103FFFF（Flash 映射区）              │
└─────────────────────────────────────────────────────────────┘
```

**错误示例（曾导致 `BURNER_ERROR_N32_VERIFY`）：**

```c
// 错误：以为 SWD 能直接读 Flash 映射地址
swd_read_memory(0x01020000, FlashArr, 4096);
```

**正确做法：**

```c
n32wb03x_read(0x01020000, FlashArr, 4096);  // 内部走 QFlash Read 算法
```

---

## 2. 源码文件与职责

| 文件 | 职责 |
|------|------|
| `Task/Task_Burner.c` | 识别 `ChipIdcode == 0x0BB11477` 后调用 `N32WB03x_ProgramRun` |
| `Task/Task_Burner.h` | N32 专用错误码 `BURNER_ERROR_N32_*`（14~18） |
| `Arithmetic/N32WB03x/N32WB03x_Program.c` | **U 盘 bin 完整烧录**（擦除 / 写入 / 校验 / 复位） |
| `Arithmetic/N32WB03x/N32WB03x.h` | 常量：DPIDR、Flash 基址、扇区大小、SRAM 布局、QFlash 偏移 |
| `Arithmetic/N32WB03x/N32WB03x_flash.c` | **底层 QFlash 擦/写/读**（算法下载 + syscall 调用） |
| `Arithmetic/N32WB03x/N32WB03x_flash.h` | 底层 API 声明 |
| `Arithmetic/N32WB03x/N32WB03x_FlashRead.c` | 分区信息读取（备用，当前烧录路径不调用） |
| `Arithmetic/SWD/SWD_host.c` | `swd_read_memory` / `swd_write_memory` / `swd_flash_syscall_exec` |
| `Arithmetic/SWD/SWD_flash.c` | **仅 STM32** 使用的 `target_flash_*` 封装 |

N32 模块 **不** 使用 `FlashBlobList`、`target_flash_program_page()` 等 STM32 算法接口。

---

## 3. 芯片识别与任务入口

`Task_Burner.c` 中在读取 SW-DP ID 后分支：

```c
if (BurnerCtrl.Info.ChipIdcode == N32WB03X_DPIDR) {   // 0x0BB11477
    BurnerCtrl.Error = N32WB03x_ProgramRun(&BurnerCtrl);
    goto exit;
}
// 以下才是 STM32：读 DBGMCU_IDCODE → FlashBlob_Get → target_flash_*
```

| 参数 | 值 | 说明 |
|------|-----|------|
| `N32WB03X_DPIDR` | `0x0BB11477` | J-Link 实测 N32WB031 |
| 源 bin | `BurnerConfigInfo.FileAddress` | 烧录器 SPI Flash 中的 bin |
| 目标地址 | `BurnerConfigInfo.FlashAddress` | config.json `flashAddr` |

---

## 4. 底层 QFlash API（`N32WB03x_flash.c`）

### 4.1 初始化 `n32wb03x_qflash_init()`

1. `swd_read_idcode()` 确认 DPIDR
2. `swd_set_target_state_hw(RESET_PROGRAM)` 目标进入 Halt
3. `swd_write_memory(0x20000F00, bkpt_stub)` 写入断点桩 `{0x00, 0xBE, 0xFE, 0xE7}`
4. `swd_write_memory(0x20001000, n32wb03x_qflash_bin)` 下载 **804 字节** QFlash 算法

算法二进制来自 SDK `n32wb03x_qflash.c` 的 `const_qflash_cmd`，与芯片上电后 SDK 自举方式一致。

### 4.2 擦除 `n32wb03x_erase_sector(addr)`

```c
n32wb03x_qflash_call(N32WB03X_QFLASH_OFF_ERASE, addr - 0x01000000, 0, 0);
// OFF_ERASE = 0xA1
```

- 传入地址为 **Flash 物理地址**（如 `0x01020000`）
- 算法内部使用 **相对偏移** `addr - N32WB03X_FLASH_BASE`
- 擦除单位：**4KB**（`N32WB03X_SECTOR_SIZE = 0x1000`）
- 擦除后内容为 **`0xFF`**

### 4.3 写入 `n32wb03x_write(addr, data, len)`

每块最大 **1024 字节**：

1. `swd_write_memory(0x20001400, data)` — 数据先放到目标 **SRAM DATA_BUF**
2. `n32wb03x_qflash_call(OFF_WRITE, flash_offset, DATA_BUF, chunk)` — QFlash 写

`OFF_WRITE = 0x135`。未擦除区域不能直接覆盖，须先擦扇区。

### 4.4 读取 `n32wb03x_read(addr, data, len)`

每块最大 **1024 字节**：

1. `n32wb03x_qflash_call(OFF_READ, flash_offset, DATA_BUF, chunk)` — QFlash 读到 DATA_BUF
2. `swd_read_memory(0x20001400, data)` — 从目标 SRAM **再经 SWD 拷回**烧录器

`OFF_READ = 0x09`。**第 2 步读的是 SRAM，不是 Flash 地址**，这是与「SWD 直读 Flash」的关键区别。

### 4.5 syscall 机制

与 STM32 相同，均通过 `swd_flash_syscall_exec()` 设置 R0~R3、SP、PC，在目标 CPU 上执行 RAM 中的 Thumb 函数：

```c
static int32_t n32wb03x_qflash_call(uint32_t offset, ...) {
    uint32_t entry = N32WB03X_ALGO_ADDR + offset;  // 0x20001000 + offset
    return swd_flash_syscall_exec(&n32wb03x_syscall, entry, arg1, arg2, arg3, 0);
}
```

| SRAM 地址 | 用途 |
|-----------|------|
| `0x20000F00` | 断点/退出桩 |
| `0x20001000` | QFlash 算法入口（804 B） |
| `0x20001400` | 读写数据缓冲 DATA_BUF |
| `0x2000B800` | 算法栈顶 |

---

## 5. 完整烧录流程（`N32WB03x_ProgramRun`）

当前 N32 业务入口，流程概要：

```
校验 FileSize / flashAddr
    ↓
n32wb03x_qflash_init()
    ↓
按 chipErase 擦除扇区（4 KB 粒度）
    ↓
循环：SPI_FLASH_Read(bin) → n32wb03x_write
    ↓
（verify=1）n32wb03x_read + memcmp
    ↓
（autoRun=1）swd_set_target_reset(0)
```

详细说明见 [N32WB03x_烧录器烧录功能实现说明.md](./N32WB03x_烧录器烧录功能实现说明.md)。

---

## 6. 错误码

| 枚举 | 值 | 含义 |
|------|-----|------|
| `BURNER_ERROR_NONE` | 0 | 成功 |
| `BURNER_ERROR_N32_INIT` | 14 | QFlash 初始化失败（ID/复位/算法下载） |
| `BURNER_ERROR_N32_ERASE` | 15 | 扇区擦除失败 |
| `BURNER_ERROR_N32_WRITE` | 16 | 扇区写入失败 |
| `BURNER_ERROR_N32_READ` | 17 | QFlash 读失败 |
| `BURNER_ERROR_N32_VERIFY` | 18 | 读回内容与预期不符（或地址未 4KB 对齐） |

失败表现：ERR LED 常亮 + 长鸣。

---

## 7. Flash 布局与测试地址选择

| 区域 | 起始 | 大小 | 说明 |
|------|------|------|------|
| MasterBoot | `0x01000000` | 8 KB | 勿随意擦写 |
| Bootsetting | `0x01002000` | 4 KB | DFU 配置 |
| APP1 | `0x01004000` | 112 KB | 主应用 |
| **APP2** | **`0x01020000`** | **112 KB** | **当前测试扇区（首 4KB）** |
| ImageUpdate | `0x0103C000` | 16 KB | OTA 辅助 |

测试地址 `0x01020000` 与 SDK `FLASH_RW` Demo 一致；若板上有 APP2 固件，擦写会破坏该分区，仅建议在测试环境使用。

修改测试扇区：改 `N32WB03x.h` 中 `N32WB03X_TEST_SECTOR_ADDR`，须 **4KB 对齐**。

---

## 8. 注意事项清单

### 8.1 算法与协议

1. **禁止** 对 `0x01000000` 起 Flash 映射区使用 `swd_read_memory` / `swd_write_memory` 做擦写或校验。
2. **必须** 使用 `n32wb03x_erase_sector` / `n32wb03x_write` / `n32wb03x_read`。
3. QFlash 算法与 SDK 804 字节 blob 及偏移（`+0x09` / `+0xA1` / `+0x135`）保持一致；升级 SDK 时需同步核对。
4. 传给算法的地址参数为 **物理地址减 `0x01000000`** 的偏移。
5. SDK 要求读/写长度 **4 字节对齐**；当前实现按 1024 字节分块，满足对齐。

### 8.2 硬件与调试

1. SWD：SWDIO、SWCLK、**nRST**（烧录器 PB0）均需连接。
2. 目标在算法执行期间应处于 **Halt**（`RESET_PROGRAM`）。
3. IAR Watch：`BurnerCtrl.Error`、`BurnerCtrl.Info.ChipIdcode`（应为 `196154487` 即 `0x0BB11477`）、`FlashArr`。
4. `FlashArr` 用堆分配；若返回 `BURNER_ERROR_BUFFER`，检查 FreeRTOS 堆大小。

### 8.3 与 config.json / STM32 配置

1. N32 已走与 STM32 相同的 U 盘 bin + `flashAddr` 流程，入口为 `N32WB03x_ProgramRun`。
2. 仍须基于 **`n32wb03x_*` API**，不能复用 `target_flash_program_page` 的 STM32 FlashBlob。
3. `config.json` 中 `flashAddr` 须与 bin 链接地址一致（如 `"0x01000000"` / `"0x01004000"`）。

### 8.4 常见故障

| 现象 | 可能原因 | 处理 |
|------|----------|------|
| `BURNER_ERROR_N32_VERIFY` | 用 SWD 直读 Flash 校验 | 改为 `n32wb03x_read` |
| 初始化失败 | SWD 接线 / 复位 / 速率 | 检查 nRST、降 SWD 时钟 |
| 擦除后非全 `0xFF` | 地址未对齐或算法未加载 | 检查 4KB 对齐与 init |
| 校验失败但不知差异位置 | 未开 verify | config 设 `"verify": 1` |

---

## 9. 相关文档

| 文档 | 内容 |
|------|------|
| [N32WB03x_烧录器烧录功能实现说明.md](./N32WB03x_烧录器烧录功能实现说明.md) | **完整烧录**改动说明与 config 配置 |
| [N32WB03x_烧录器Flash擦写信息手册.md](./N32WB03x_烧录器Flash擦写信息手册.md) | 芯片参数、分区表、SDK API |
| SDK `n32wb03x_qflash.c` | QFlash 算法源与 `const_qflash_cmd` 定义 |

---

*实现以工程内 `Arithmetic/N32WB03x/` 源码为准；量产参数请以 Nationstech 官方手册及最新 SDK 为准。*
