# USB 模式流程

> **适用工程**：`OfflineBurner-main`（N32 多路并行离线烧录器）  
> **相关源码**：`User/main.c`、`Arithmetic/BurnerConfig.c`、`Task/Task_Key.c`、`Task/Task_USB.c`、`Task/Task_Burner.c`、`Task/Task_Led.c`、`Arithmetic/MSC/src/hw_config.c`、`FlashLayout.h`  
> **整理目的**：分阶段阅读程序时，说明 USB 模式从初始化、进入、运行、退出到复位后生效的完整链路。

---

## 一、流程总览

```text
上电
  BurnerConfig()     // 挂载 FAT、读 SPI 配置、若有 U 盘 bin/hex 则导入程序区
  Set_System()       // USB 引脚、PA10 默认低、MAL
  USB_Init()         // USB 协议栈
  Beep(50)           // 短鸣（几乎每次上电都有）
  Task_Process()     // 协作式任务调度，正常烧录

长按按键
  Key_Task → USB_Mount()   // PA10 拉高，PC 识别为 U 盘
  Burner_Task 锁定所有端口，烧录停止
  LED_Task 切换为呼吸灯

USB 模式中（PC 操作）
  拖入 bin/hex、修改 config.json 等
  → 仅写入 SPI「文件系统分区」（FAT），尚未更新程序区与 BurnerConfigInfo

短按按键（正常退出）
  Key_Task → USB_Reset()   // 立刻 USB_Unload + 长鸣 + 启动 1s 复位倒计时
  USB_Task → 倒计时到 0 后 NVIC_SystemReset()

复位后再 BurnerConfig()
  若 U 盘根目录有待导入 bin/hex → 拷入 Target Program 区并删除源文件（绿/蓝灯快闪）
  同步 config.json ↔ BurnerConfigInfo ↔ SPI ConfigInfo 区
  Task_Process()     // 恢复正常烧录调度
```

---

## 二、上电初始化

### 2.1 调用顺序（`main()`）

| 顺序 | 函数 | 作用 |
|------|------|------|
| 1 | `BurnerConfig()` | 挂载/格式化 FAT、读 SPI ConfigInfo、扫描并导入固件、同步 `config.json` |
| 2 | `Set_System()` | GPIO（含 PA10）、MAL 等 USB 硬件相关配置 |
| 3 | `Set_USBClock()` / `USB_Interrupts_Config()` | USB 48 MHz 时钟与中断 |
| 4 | `USB_Init()` | USB 设备协议栈初始化 |
| 5 | `Beep(50)` | 配置完成提示音 |
| 6 | `Task_Process()` | 进入任务调度主循环 |

**说明**：此时 PA10 为低电平，**尚未**进入 USB 模式；USB 栈已就绪，等待长按 `USB_Mount()` 后才对 PC 可见。

### 2.2 `BurnerConfig()` 上电时做了什么

按源码执行顺序，主要步骤为：

1. **挂载文件系统**（`f_mount("0:")`）  
   - 对应 SPI 地址 `SPI_FLASH_FILE_SYSTEM_ADDRESS`（`0x00400000` 起）  
   - 若无 FAT，则 `f_mkfs` 格式化后再挂载  

2. **检查编程器自升级**（`0:firmware/` 目录下的 `.bin`）  
   - 若存在，则写入 `SPI_FLASH_FIRMWARE_ADDRESS` 并 **立即复位**（与目标程序导入不同）  

3. **读取 SPI ConfigInfo 区**（`0x00000000`）  
   - 二进制结构体 `BurnerConfigInfo_t` + CRC32  
   - PC 通过 U 盘 **看不到** 此区域  

4. **检查目标程序导入**（U 盘根目录 `0:` 下的 `.bin` / `.hex`）  
   - 若有：复制到 `SPI_FLASH_PROGRAM_ADDRESS`（`0x00100000`），删除 U 盘源文件，更新文件 CRC  
   - **此阶段** 才会出现绿/蓝灯快速交替闪烁  

5. **同步 `config.json`**  
   - 读 U 盘 `0:config.json`，与内存中 `BurnerConfigInfo` 双向合并  
   - 若 JSON 内容变化则写回 FAT；最后将 `BurnerConfigInfo` 写回 SPI ConfigInfo 区  

6. **维护说明文件**  
   - 必要时创建/更新 `readme.txt`、`supported.txt`  

---

## 三、SPI Flash 分区（与 USB 的关系）

```text
0x00000000  ConfigInfo        ← BurnerConfigInfo（MCU 裸读，PC 不可见）
0x00001000  IAP Firmware      ← 编程器自身固件升级区
0x00021000  Program Verify    ← 目标程序 CRC 校验区
0x00100000  Target Program    ← 离线烧录用的目标 bin/hex 镜像
0x00400000  File System (FAT) ← PC 看到的 U 盘内容（config.json、bin 等）
```

| PC 在 U 盘中的操作 | 实际写入位置 | 何时生效于烧录 |
|--------------------|--------------|----------------|
| 根目录拖入 `.bin` / `.hex` | File System 分区 | **复位后** `BurnerConfig` 导入 Target Program 区 |
| 修改 `config.json` | File System 分区 | **复位后** `BurnerConfig` 同步到 `BurnerConfigInfo` 与 ConfigInfo 区 |
| 放入 `firmware/` 下 bin | File System 分区 | **当次** `BurnerConfig` 检测到后立即写 IAP 区并复位 |

---

## 四、进入 USB 模式

### 4.1 触发方式

- **长按按键** → `Key_Task` → `Key_LongPressEvent()` → `USB_Mount()`  
- `USB_Mount()` 将 **PA10 拉高**，USB 设备对主机可见（Mass Storage）  

### 4.2 进入后的系统行为

| 模块 | 行为 |
|------|------|
| `Burner_Task` | 检测到 `USB_StateGet() != 0`，调用 `Burner_LockAllPorts()`，**停止一切烧录调度** |
| `LED_Task` | 正常模式为 RUN 灯慢闪；USB 模式下改为 **RUN 灯呼吸**（约 4 s 周期） |
| `Key_Task` | 仍运行；短按走退出流程，长按无效（已在 USB 模式） |
| `USB_Task` | 监视枚举超时；若已短按退出则负责复位倒计时 |

### 4.3 USB 模式中的 PC 操作

- 将 **bin / hex** 拖到 U 盘 **根目录**（`0:`）  
- 编辑 **config.json**（`autoBurn`、`chipErase`、`flashAddr` 等）  
- 上述写入 **只落在 FAT 文件系统分区**，不会立刻改变 Target Program 区或 SPI ConfigInfo 区  

---

## 五、退出 USB 模式

### 5.1 路径 A：短按按键（正常退出，会复位）

```text
短按
  Key_Task → Key_ClickEvent()
    若 USB_StateGet() != 0 → USB_Reset()
      USB_Unload()          // PA10 拉低，U 盘立刻从 PC 消失
      Beep(500)             // 长鸣提示
      USB_Reset_Timer = 10  // 100ms × 10 = 1 s

USB_Task（每 100 ms）
  USB_Reset_Timer 递减
  到 0 → NVIC_SystemReset()
```

**分工要点**：

- **短按的处理入口在 `Key_Task`**，不是 `USB_Task`  
- **`USB_Reset()`** 负责立刻下线 U 盘并启动倒计时  
- **`USB_Task`** 只负责倒计时归零后执行 **系统复位**  

### 5.2 路径 B：3 s 内未枚举成功（异常退出，不复位）

`USB_Task` 中：若已进入 USB 模式（PA10 高）超过约 **3 s**（30 × 100 ms），且 USB 设备状态仍不是 `CONFIGURED`，则：

- 调用 `USB_Unload()` 下线 U 盘  
- `Beep(300)` 短鸣  
- **不会** 触发 `NVIC_SystemReset()`  

此路径下，U 盘 FAT 中已复制的文件仍保留，待下次上电或再次进入 USB 后由 `BurnerConfig` 处理。

---

## 六、复位后配置生效

短按退出并复位后，再次执行 `BurnerConfig()`（与冷上电相同入口）：

| 上次 USB 中的改动 | 复位后行为 |
|-------------------|------------|
| 根目录有新 **bin / hex** | 导入 `SPI_FLASH_PROGRAM_ADDRESS`，删除 U 盘源文件，计算并写入校验 CRC；导入过程中 **绿/蓝灯快闪** |
| 仅修改 **config.json** | 同步 JSON ↔ `BurnerConfigInfo` ↔ SPI ConfigInfo；**通常无** bin 导入那种快闪 |
| 无任何新 bin、config 未变 | 跳过导入，仅做常规挂载与配置校验；**不闪灯**（仍有 `Beep(50)`） |

随后进入 `Task_Process()`，烧录任务按更新后的配置从 SPI Target Program 区读取镜像并调度各端口。

---

## 七、指示灯与蜂鸣器

| 场景 | 表现 |
|------|------|
| 每次 `BurnerConfig()` 结束 | `Beep(50)` 短鸣 |
| 导入 bin/hex 到 Target Program 区 | RUN / ERR 灯 **快速交替闪烁**（擦块闪 ERR，写数据闪 RUN） |
| 仅同步 config.json | 一般不触发上述快闪 |
| USB 模式运行中 | RUN 灯 **呼吸**（`LED_Task`） |
| 短按退出 USB | `Beep(500)` 长鸣，约 1 s 后复位 |
| 3 s 枚举失败自动下线 | `Beep(300)` |

### 7.1 为何「刚上电」常常看不到蓝绿快闪？

**不是因为「上次没进 USB」或「USB 没改动」**，而是：

- 快闪 **仅出现在** U 盘 FAT 根目录 **存在待导入的 bin/hex** 且正在写入 Target Program 区时  
- 若 bin 已在上一轮导入并删除，或从未拖入新固件，则 `BurnerConfig` 跳过导入循环 → **不闪**  
- 只改 `config.json` 也不会走 bin 导入循环 → **不闪**  

这与 `main()` 里几乎每次都有的 **`Beep(50)`** 是两件不同的事。

---

## 八、相关任务一览

| 任务 | 周期 | USB 相关职责 |
|------|------|--------------|
| `Key_Task` | 10 ms | 长按 `USB_Mount`；USB 模式下短按 `USB_Reset` |
| `USB_Task` | 100 ms | 3 s 枚举超时 `USB_Unload`；复位倒计时 `NVIC_SystemReset` |
| `Burner_Task` | 10 ms | USB 模式下 `Burner_LockAllPorts`，停止烧录 |
| `LED_Task` | 50 ms | USB 模式呼吸灯；正常模式 RUN 慢闪 |
| `BurnerConfig()` | 上电/复位一次 | FAT 挂载、bin 导入、config 同步（非周期任务） |

---

## 九、与最初理解的对照（修正版）

以下为经源码核对后的 **推荐表述**，可作为阅读笔记：

1. 上电时 **`BurnerConfig` → `Set_System` → `USB_Init`** 完成配置与 USB 栈初始化；此时 **未** 进入 USB 模式。  
2. **长按** 按键进入 USB 模式后，**所有烧录端口被锁定**，PC 可见 U 盘。  
3. USB 模式中向 U 盘写入 bin 或修改 config，**只更新 SPI 文件系统分区**；Target Program 区与 ConfigInfo 区 **要等复位后** 的 `BurnerConfig` 才更新。  
4. **短按** 触发 **`Key_Task` 中的 `USB_Reset()`**（立刻下线 U 盘）；**约 1 s 后** 由 **`USB_Task`** 调用 **`NVIC_SystemReset()`**。  
5. 复位后再次 `BurnerConfig`：有 bin/hex 则导入程序区；config 始终参与同步；完成后 **`Task_Process()`** 恢复正常烧录调度。  
6. 上电不闪蓝绿灯，是因为 **U 盘分区里没有待导入的 bin/hex**，而非单纯「USB 未作改动」。

---

## 十、进一步阅读

- SPI 分区细节：`FlashLayout.h`  
- 配置字段默认值：`Arithmetic/BurnerConfig.h`  
- 任务调度机制：`phase/任务调度与计时中断.md`
