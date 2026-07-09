# N32WB03x 烧录器 Flash 擦写信息手册

> 本文档汇总 **USB 离线烧录器（OfflineBurner）** 与 **N32WB03x 蓝牙芯片** 相关的 Flash 擦写参数与分区参考。  
> **已实现代码、调用流程及 QFlash 与 SWD 直读的区别，请参阅：[N32WB03x_烧录器Flash擦写实现说明.md](./N32WB03x_烧录器Flash擦写实现说明.md)**  
> 信息来源：本目录 `USB_烧录器功能说明文档.md`、`FLASH_RW` 示例代码，以及 SDK 中 QFlash/DFU 相关源码。

**文档版本**：1.1  
**整理日期**：2026-06-06  
**目标芯片**：N32WB03x（以 N32WB031 + N32WB031_STB 评估板为例）

---

## 1. 总体说明

| 项目 | 说明 |
|------|------|
| 烧录器 | 基于 STM32F103 的 OfflineBurner USB 离线编程器 |
| 目标芯片 | Nationstech N32WB03x 系列蓝牙 SoC（Cortex-M0） |
| 主要编程接口 | **SWD**（2 线：SWDIO + SWCLK，需 nRST） |
| 当前烧录器默认支持 | STM32 各系列（Flash 基址 `0x08000000`） |
| N32WB03x 适配状态 | **已实现单扇区擦写测试**（QFlash RAM 算法）；完整 bin 烧录待扩展 |

N32WB03x 内部程序存储为 **QSPI Flash（QFlash）**，SDK 通过将 **RAM 中运行的 Flash 算法** 完成擦写，而非典型 STM32 内置 Flash 控制器寄存器方式。烧录器扩展时必须实现类似的 **RAM Flash Loader 算法**。

---

## 2. 烧录器（OfflineBurner）操作要点

### 2.1 硬件 SWD 接口（烧录器侧）

| 烧录器 GPIO | 功能 | 说明 |
|-------------|------|------|
| PB13 | SWD-SCK | SWD 时钟 |
| PB12 | SWD-SDIO-OUT | SWD 数据输出（经电阻接 PB14） |
| PB14 | SWD-SDIO-IN | SWD 数据输入 |
| PB0 | SWD-RST | 目标芯片复位 |

### 2.2 U 盘烧录流程

1. 长按按键进入 U 盘模式，根目录出现 `config.json`
2. 拖入 **单个** `.bin` 文件（文件名不可用中文）
3. 单击按键或重新上电，固件复制到烧录器内部 SPI Flash
4. SWD 连接目标板，自动或手动触发烧录

### 2.3 config.json 关键字段（烧录器侧）

```json
{
  "file": "",
  "version": "0.11",
  "autoBurn": 1,
  "chipErase": 0,
  "readProtection": 0,
  "autoRun": 1,
  "verify": 0,
  "flashAddr": "0x08000000"
}
```

| 字段 | 含义 | N32WB03x 建议值 |
|------|------|-----------------|
| `flashAddr` | 固件烧录起始地址 | **`0x01000000`**（非 STM32 的 `0x08000000`） |
| `chipErase` | 是否全片擦除 | 完整烧录方案建议 `1`；仅更新 APP 可 `0` 并按扇区擦 |
| `verify` | 烧录后校验 | 建议 `1` |
| `autoRun` | 烧录后复位运行 | 建议 `1` |

### 2.4 烧录器 Flash 编程 API（需为 N32WB03x 实现）

烧录器框架（`flash_blob.c` / `Task_Burner.c`）期望的算法接口：

```c
typedef struct program_target {
    uint32_t (*init)(uint32_t flash_start, uint8_t *flash_buf, uint32_t clock);
    uint32_t (*uninit)(uint32_t flash_start);
    uint32_t (*erase_chip)(void);
    uint32_t (*erase_sector)(uint32_t addr);
    uint32_t (*program_page)(uint32_t addr, const uint8_t *buf, uint32_t size);
    uint32_t (*verify)(uint32_t addr, const uint8_t *buf, uint32_t size);
    uint32_t (*set_rdp)(uint8_t rdp_level);
} program_target_t;
```

芯片识别结构（`FlashBlobList_t`）需新增 N32WB03x 条目，字段包括 `DevId`、`FlashSizeAddr`、`FlashSize[]`、`prog_flash` 等。

算法参考工程：[OfflineBurnerAlgo](https://gitee.com/sunny-tipsy/OfflineBurnerAlgo.git)

---

## 3. N32WB03x 芯片基本信息

| 参数 | 值 |
|------|-----|
| 内核 | ARM Cortex-M0 r0p0 |
| 最高主频 | 64 MHz（HSI，本 Demo 配置） |
| 程序 Flash（QFlash） | **256 KB**（本 SDK 工程配置 `IROM=0x01000000, 0x40000`） |
| SRAM | 48 KB（`0x20000000`，大小 `0xC000`） |
| Flash 别名基址 | **`0x01000000`**（`FLASH_BASE`） |
| 评估板 | N32WB031_STB |

---

## 4. QFlash 擦写特性（来自 SDK 驱动）

### 4.1 关键常量

定义于 `firmware/n32wb03x_std_periph_driver/inc/n32wb03x_qflash.h`：

| 常量 | 值 | 说明 |
|------|-----|------|
| `FLASH_BASE` | `0x01000000` | 映射基址 |
| `FLASH_PAGE_SIZE` | `0x100`（256 B） | 页大小 |
| `FLASH_SECTOR_SIZE` | `0x1000`（4 KB） | **扇区大小（擦除单位）** |
| 地址偏移 | 物理地址 **− 0x01000000** | 传给内部算法时使用 |

### 4.2 API 行为

| 函数 | 作用 | 要点 |
|------|------|------|
| `Qflash_Init()` | 将 `const_qflash_cmd`（804 字节）复制到 RAM，绑定擦/写/读函数指针 | 算法在 RAM 中执行 |
| `Qflash_Erase_Sector(addr)` | 擦除 **一个扇区**（4 KB） | 擦除后内容为 `0xFF` |
| `Qflash_Write(addr, data, len)` | 写入数据 | **`len` 须 4 字节对齐** |
| `Qflash_Read(addr, data, len)` | 读取数据 | **`len` 须 4 字节对齐** |

### 4.3 返回值（`ReturnMsg`）

| 值 | 含义 |
|----|------|
| `FlashOperationSuccess` | 成功 |
| `FlashWriteRegFailed` | 写寄存器失败 |
| `FlashTimeOut` | 超时 |
| `FlashIsBusy` | Flash 忙 |
| `FlashQuadNotEnable` | Quad 模式未使能 |
| `FlashAddressInvalid` | 地址无效 |

### 4.4 算法二进制位置（供逆向/移植参考）

`n32wb03x_qflash.c` 中 RAM 函数入口偏移：

| 操作 | RAM 内偏移 |
|------|-----------|
| Read | `+ 0x09` |
| Erase Sector | `+ 0xA1` |
| Write | `+ 0x135` |
| 算法总长度 | `0x324`（804 字节） |

烧录器可通过 SWD 将等效算法下载到目标 RAM 并调用，或参考 J-Link 对 N32WB031 的 Flash Loader 实现。

### 4.5 外部 QSPI Flash 芯片 ID（型号识别）

`system_n32wb03x.c` 中 `read_flash_ID()` 返回值：

| Flash ID | 对应型号 |
|----------|----------|
| `0x001340c4` | N32WB031KEQ7-1 |
| `0x00136085` | N32WB031KEQ6-1 / KEQ6-2 |

---

## 5. Flash 内存映射（256 KB 方案）

来源：`middlewares/.../dfu/ns_dfu_boot.h`、各工程 `.sct` 链接脚本。

| 区域 | 起始地址 | 大小 | 结束地址 | 说明 |
|------|----------|------|----------|------|
| MasterBoot | `0x01000000` | 8 KB (`0x2000`) | `0x01001FFF` | 主引导 |
| Bootsetting | `0x01002000` | 4 KB (`0x1000`) | `0x01002FFF` | 启动配置（Bank 激活等） |
| APP Data | `0x01003000` | 4 KB (`0x1000`) | `0x01003FFF` | 应用数据区 |
| APP1 | `0x01004000` | 112 KB (`0x1C000`) | `0x0101FFFF` | 应用程序 Bank1 |
| APP2 | `0x01020000` | 112 KB (`0x1C000`) | `0x0103BFFF` | 应用程序 Bank2（OTA 双 Bank） |
| ImageUpdate | `0x0103C000` | 16 KB (`0x4000`) | `0x0103FFFF` | 固件升级辅助区 |
| **合计** | `0x01000000` | **256 KB** | `0x0103FFFF` | |

### 5.1 其他常用固定地址

| 地址 | 用途 |
|------|------|
| `0x01001FF0` | OTA 模式下固件认证 Tag（`AUTH_ADDRESS`，可选） |
| `0x0103B000` | BLE 配对 Bond 数据区（`BOND_DATA_BASE_ADDR`，位于 APP2 末尾 4 KB） |

### 5.2 本目录 FLASH_RW Demo 测试地址

`FLASH_RW/src/main.c`：

- 测试地址：**`0x01020000`**（APP2 起始扇区）
- 测试长度：**4096 字节**（1 个扇区）
- 流程：Init → Erase → 验证全 `0xFF` → Write → Read 比对 → LED2 亮表示成功

> 注意：在已有固件的评估板上直接擦写 `0x01020000` 会破坏 APP2 区数据，仅适合独立测试。

---

## 6. SWD 调试与芯片识别

### 6.1 SWD 识别参数（J-Link 实测，N32WB031）

| 参数 | 值 |
|------|-----|
| SW-DP ID（DPIDR） | **`0x0BB11477`** |
| CPUID | `0x410CC200`（Implementer 0x41，Cortex-M0 r0p0） |
| AP[0] | AHB-AP，IDR = `0x04770021` |
| 推荐 SWD 速率 | ≤ 4 MHz（J-Link 日志使用 5 MHz 亦成功） |
| J-Link 设备名 | `N32WB031` |

### 6.2 目标 SWD 引脚

- 标准 2 线 SWD：**SWDIO、SWCLK**
- 需要 **nRST** 复位控制（烧录器 PB0 对应）
- SDK 中 SWD 复用：`GPIO_AF0_SWD` / `GPIO_AF6_SWD`（PA4/PA5 等，与 UART DFU 引脚复用）

### 6.3 与 STM32 识别机制的差异

| 项目 | STM32（烧录器现支持） | N32WB03x |
|------|----------------------|----------|
| 识别寄存器 | `DBGMCU_IDCODE`（如 `0x1FFFF7E0`） | **SW-DP ID `0x0BB11477`** |
| Flash 大小寄存器 | 设备专属地址 | 需用 QSPI ID 或固定 256 KB |
| 编程方式 | 内置 Flash 控制器 | **QFlash RAM 算法** |

烧录器 `FlashBlobList[]` 中 **不能** 直接套用 STM32 条目，需新增 N32WB031 专用算法。

---

## 7. 擦写操作规范

### 7.1 扇区擦除

- **最小擦除单位**：4 KB（`0x1000`）
- **地址要求**：起始地址应 **4 KB 对齐**（如 `0x01004000`、`0x01020000`）
- 擦除后扇区内容为 **`0xFF`**
- DFU/OTA 流程：每次写入前先对目标扇区调用 `Qflash_Erase_Sector()`

### 7.2 数据写入

- 写入长度须 **4 字节对齐**
- 页大小 256 B，驱动内部按 QFlash 时序处理
- 未擦除区域不能直接覆盖写入（需先擦除对应扇区）

### 7.3 全片擦除 vs 扇区擦除

| 方式 | 适用场景 |
|------|----------|
| 全片擦除 | 首次量产、完整 DFU 布局烧录（MasterBoot + Bootsetting + APP） |
| 扇区擦除 | OTA 增量更新、FLASH_RW 类局部读写测试 |

### 7.4 标准 DFU 多镜像烧录顺序（完整固件）

参考 SDK DFU 方案及烧录器扩展设计：

```
1. （可选）全片擦除
2. 烧录 MasterBoot      → 0x01000000
3. 烧录 Bootsetting     → 0x01002000
4. 烧录 APP1            → 0x01004000
5. （可选）烧录 APP2    → 0x01020000
6. （可选）烧录 ImageUpdate → 0x0103C000
7. 复位并运行
```

### 7.5 单镜像简易烧录（如 FLASH_RW Demo）

仅烧录单个应用程序、无 Bootloader 分区的场景：

| 参数 | 值 |
|------|-----|
| 链接起始地址 | `0x01000000` |
| config.json `flashAddr` | `"0x01000000"` |
| 镜像大小上限 | 256 KB |

---

## 8. Bootsetting 数据结构（多 Bank 烧录必读）

定义于 `ns_dfu_boot.h` 的 `NS_Bootsetting_t`：

```c
typedef struct {
    uint32_t start_address;
    uint32_t size;
    uint32_t crc;
    uint32_t version;
    uint32_t activation;   // YES=0x00000001, NO=0xFFFFFFFF
    uint32_t reserve[5];
} NS_Bank_t;

typedef struct {
    uint32_t crc;
    uint32_t master_boot_force_update;
    NS_Bank_t app1;
    NS_Bank_t app2;
    NS_Bank_t ImageUpdate;
    uint8_t public_key[64];
} NS_Bootsetting_t;
```

关键地址宏：

```c
#define NS_MASTERBOOT_START_ADDRESS     0x01000000
#define NS_BOOTSETTING_START_ADDRESS    0x01002000
#define NS_APP1_START_ADDRESS           0x01004000
#define NS_APP2_START_ADDRESS           0x01020000
#define NS_IMAGE_UPDATE_START_ADDRESS   0x0103C000
```

完整 DFU 烧录时，除写入二进制外还需正确配置 Bootsetting 中的 Bank 激活标志与 CRC。

---

## 9. 烧录器算法扩展检查清单

在 OfflineBurner 中支持 N32WB03x 需完成：

- [ ] 新增 `FlashBlobList` 条目（DevId 建议用 SW-DP ID 低 12 位或厂商约定值）
- [ ] 实现 `erase_sector` / `program_page` / `verify`（基于 QFlash RAM 算法或 J-Link FLM 移植）
- [ ] 默认 `flashAddr` 改为 `0x01000000`
- [ ] 支持 4 KB 扇区对齐擦除
- [ ] 写入长度 4 字节对齐校验
- [ ] 复位时序验证（nRST + AIRCR 软件复位）
- [ ] （可选）多 Bank / Bootsetting 配置烧录流程
- [ ] （可选）读保护 RDP 支持

---

## 10. 其他烧录途径（供对照）

| 方式 | 说明 |
|------|------|
| Keil/J-Link SWD | 设备选 `N32WB031`，直接下载到 `0x01000000` |
| USB DFU | VID `19F5` / PID `4537`（文档记载，非本 SWD 烧录器路径） |
| UART 串口 DFU | Bootloader 强制进入 USART DFU 模式（`ns_dfu_boot_force_usart_dfu`） |

---

## 11. 关键源码与文档索引

| 路径 | 内容 |
|------|------|
| `FLASH_RW/USB_烧录器功能说明文档.md` | OfflineBurner 完整功能说明 |
| `FLASH_RW/src/main.c` | QFlash 擦读写示例 |
| `FLASH_RW/readme.txt` | Demo 说明（LED1=失败，LED2=成功） |
| `firmware/n32wb03x_std_periph_driver/src/n32wb03x_qflash.c` | QFlash 驱动与算法二进制 |
| `firmware/n32wb03x_std_periph_driver/inc/n32wb03x_qflash.h` | 扇区/页大小定义 |
| `firmware/CMSIS/device/n32wb03x.h` | `FLASH_BASE`、`SRAM_BASE` |
| `middlewares/.../dfu/ns_dfu_boot.h` | Flash 分区地址定义 |
| `FLASH_RW/MDK-ARM/flash_rw.uvprojx` | `IROM(0x1000000,0x40000)` 链接配置 |

---

## 12. 注意事项

1. **地址空间不同**：N32WB03x 为 `0x01000000`，烧录器默认 STM32 地址 `0x08000000` 必须修改。
2. **算法类型不同**：QFlash 需 RAM Loader，不能照搬 STM32 寄存器编程算法。
3. **擦除粒度**：按 **4 KB 扇区** 擦除，避免按 STM32 的 page/sector 大小误配。
4. **对齐要求**：写入/读取长度必须 **4 字节对齐**。
5. **中断**：SDK 中 QFlash 操作会 `__set_PRIMASK(1)` 关中断；烧录器算法运行时目标应处于 **Halt** 状态。
6. **双 Bank 布局**：量产/OTA 方案需按分区烧录并配置 Bootsetting，不能只烧 APP 镜像。
7. **FLASH_RW 测试区** `0x01020000` 属于 APP2，测试前确认是否可覆盖该分区。

---

## 13. 待进一步确认项

| 编号 | 内容 | 建议获取方式 |
|------|------|--------------|
| T1 | N32WB03x 读保护（RDP）具体级别与选项字节地址 | 芯片数据手册 / NSUtil |
| T2 | 512 KB 型号 Flash 布局差异 | 对应型号 SDK 或手册 |
| T3 | J-Link N32WB031 Flash Loader 二进制 | SEGGER 安装目录或反编译 FLM |
| T4 | 全片擦除耗时与最大 SWD 时钟 | 实测 |
| T5 | OfflineBurner `FlashBlobList` 中 DevId 官方约定值 | 参考 OfflineBurnerAlgo 或实测 |

---

*本文档为开发与配置参考，具体量产参数请以 Nationstech 官方手册及最新 SDK 为准。*
