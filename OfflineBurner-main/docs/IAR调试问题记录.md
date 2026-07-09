# OfflineBurner IAR 调试问题记录

本文档记录在 IAR Embedded Workbench 8.20.2 环境下编译、下载、调试 OfflineBurner 项目时遇到的问题及解决方案。

---

## 环境信息

| 项目 | 说明 |
|------|------|
| IDE | IAR Embedded Workbench for ARM 8.20.2 |
| 目标芯片 | STM32F103CB（128 KB Flash / 20 KB RAM） |
| 工程配置 | Debug（主程序，Bootloader 预留 `0x08000000`–`0x08001FFF`） |
| 推荐调试器 | J-Link / ST-Link / CMSIS-DAP |

---

## 问题一：调试时内存访问错误

### 现象

下载并调试程序时，在 `Get_SerialNum()` 函数处停止，日志报错：

```
User error: Memory access error. Trying to read outside linked memory at address 0x1ffff7e8 when PC is 0xe92e. Check your memory configuration.
Unable to execute: driver error.
```

对应代码位置（`Arithmetic/MSC/src/hw_config.c`）：

```c
#define ID1  (0x1FFFF7E8)
#define ID2  (0x1FFFF7EC)
#define ID3  (0x1FFFF7F0)

void Get_SerialNum(void)
{
    Device_Serial0 = *(uint32_t*)ID1;  // ← 报错行
    Device_Serial1 = *(uint32_t*)ID2;
    Device_Serial2 = *(uint32_t*)ID3;
    // ...
}
```

该函数在 USB 初始化时被调用（`Arithmetic/MSC/src/usb_prop.c` → `MASS_init()`），用于读取芯片唯一 ID 并生成 USB 序列号字符串。

### 原因分析

1. **访问地址合法**：`0x1FFFF7E8` / `0x1FFFF7EC` / `0x1FFFF7F0` 是 STM32F103 的 96 位唯一设备 ID（UID）寄存器地址，属于 ST 官方 USB 例程的标准写法，在真实芯片上运行没有问题。

2. **调试器配置错误**：工程 `Project.ewd` 中调试驱动为 **`ARMSIM_ID`（ARM 指令集模拟器）**，而非硬件调试器。模拟器只能访问链接脚本中定义的 Flash/RAM 区域，无法访问系统存储区。

3. **芯片型号未选择**：`Project.ewp` 中 `OGChipSelectEditMenu` 为 `Default None`，未指定具体 STM32 型号。

4. **链接脚本未包含系统区**：`User/stm32f103xB.icf` 仅定义了 Flash（`0x08002000`–`0x0801FFFF`）和 RAM（`0x20000000`–`0x20004FFF`），未包含 UID 所在的系统存储区。IAR C-SPY 按此内存映射校验访问，导致报错。

### 解决方案

#### 方案 A：改用硬件调试（推荐）

1. **Project → Options → Debugger → Setup**
   - Driver 改为 **J-Link**（或 ST-Link / CMSIS-DAP）
   - 不要选择 **Simulator**

2. **Project → Options → General → Device**
   - 选择 **STM32F103CB**（或与硬件一致的型号）

3. 连接调试器，重新 **Download and Debug**

#### 方案 B：扩展调试器内存映射（需单步调试 UID 读取时）

**Project → Options → Debugger → Memory Configuration**，添加：

```
0x1FFFF000 - 0x1FFFFFFFF   (System memory / UID)
```

或取消勾选 **Use memory configuration from linker command file**。

#### 方案 C：跳过该断点

若仅验证整体功能，不要单步进入 `Get_SerialNum()`，直接 **Run** 继续运行即可。

---

## 问题二：链接失败（RAM 溢出 + LZ77 压缩冲突）

### 现象

按问题一的方案 A 修改后，编译链接时报错：

```
Error[Lp011]: section placement failed
    unable to allocate space for sections/blocks with a total estimated minimum size of 0x526c bytes (max align 0x8) in <[0x20000000-0x20004fff]> (total uncommitted space 0x5000).

Error[Lp021]: the destination for compressed initializer batch "P2-1" is placed at an address that is dependent on the size of the batch, which is not allowed when using lz77 compression. Consider using "initialize by copy with packing = zeros" (or none) instead.

Error while running Linker
```

### 原因分析

在 IAR 中选择 **STM32F103CB** 后，链接器自动切换为 IAR 自带的 **`generic_cortex.icf`**，且 **`IlinkIcfOverride = 0`**（未勾选 Override），导致项目自定义链接脚本 **`User/stm32f103xB.icf` 未生效**。

| 配置项 | generic_cortex.icf（错误） | stm32f103xB.icf（正确） |
|--------|---------------------------|------------------------|
| 中断向量表起始 | `0x08000000` | `0x08002000`（Bootloader 预留 8 KB） |
| CSTACK | 2 KB | 2 KB |
| HEAP | **2 KB** | **256 B** |
| 初始化方式 | `initialize by copy` + LZ77 压缩 | `initialize by copy with packing = none` |

**Lp011**：程序 RAM 总需求约 **21 KB**（`0x526C`），而 STM32F103CB 仅有 **20 KB**（`0x5000`）。多出的 2 KB 堆空间导致溢出约 620 字节。

**Lp021**：LZ77 压缩初始化与当前段布局冲突。

> 注意：向量表地址错误（`0x08000000` vs `0x08002000`）还会导致主程序覆盖 Bootloader 区域，即使链接通过也无法正常工作。

### 解决方案

#### 1. 强制使用项目链接脚本

**Project → Options → Linker → Config**：

- 勾选 **Override default**（对应 `IlinkIcfOverride = 1`）
- 链接配置文件设为：`User/stm32f103xB.icf`

或在 `Project.ewp` 的 Debug 配置中确认：

```xml
<name>IlinkIcfOverride</name>
<state>1</state>
<name>IlinkIcfFile</name>
<state>$PROJ_DIR$\..\User\stm32f103xB.icf</state>
```

#### 2. 修改链接脚本初始化方式

在 `User/stm32f103xB.icf` 中，将：

```
initialize by copy { readwrite };
```

改为：

```
initialize by copy with packing = none { readwrite };
```

#### 3. 重新编译

1. 关闭并重新打开 `Project.eww`（从磁盘重新加载）
2. **Project → Clean**
3. 按 **F7** 重新编译

#### 4. 验证链接成功

打开 `Project/Debug/List/Project.map`，确认出现以下内容：

```
define block CSTACK with size = 0x800 ...
define block HEAP with size = 0x100 ...
"A0": place at 0x08002000 { ro section .intvec };
initialize by copy with packing = none { readwrite };
```

修改后 RAM 占用约 **19.3 KB**，在 20 KB 限制内可正常链接。

---

## 若仍报 RAM 不足

可进一步尝试：

1. 在 `User/stm32f103xB.icf` 中将 `__ICFEDIT_size_cstack__` 从 `0x800` 略减（如 `0x600`），需确保程序不发生栈溢出。
2. **Project → Options → General → Library Configuration** 选用更小的 C 库（如 Normal → Small）。

---

## 正确工程配置汇总

| 配置项 | 路径 | 正确值 |
|--------|------|--------|
| 芯片型号 | General → Device | STM32F103CB |
| 调试驱动 | Debugger → Setup → Driver | J-Link / ST-Link / CMSIS-DAP |
| 链接脚本 Override | Linker → Config | **勾选** Override default |
| 链接脚本文件 | Linker → Config | `User/stm32f103xB.icf` |
| 向量表地址 | stm32f103xB.icf | `0x08002000` |
| 堆大小 | stm32f103xB.icf | `0x100`（256 B） |

---

## 编译顺序提醒

本项目带 Bootloader，完整固件需按以下顺序编译：

1. 先编译 **Bootloader** 配置
2. 再编译 **Debug** 或 **Release** 主程序（Post-build 脚本会合并 Bootloader 与主程序）

首次编译前建议执行 `Script/init.bat` 安装 Python 依赖；若无 Python 环境，可关闭 Post-build 命令并手动配置 Output Converter 输出 `.bin` 文件。

---

## 相关文件

| 文件 | 说明 |
|------|------|
| `Project/Project.ewp` | IAR 工程配置（芯片、链接器） |
| `Project/Project.ewd` | IAR 调试器配置 |
| `User/stm32f103xB.icf` | 项目链接脚本 |
| `Arithmetic/MSC/src/hw_config.c` | `Get_SerialNum()` 函数 |
| `Project/Debug/List/Project.map` | 链接结果映射（排查 RAM/Flash 占用） |

---

*文档生成日期：2026-06-05*
