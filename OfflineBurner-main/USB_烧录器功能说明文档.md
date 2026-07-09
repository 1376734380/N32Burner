# USB烧录器功能说明文档

## 项目概述

这是一个基于STM32F103的离线编程器（USB烧录器），专门用于烧录各种STM32系列微控制器。它支持离线烧录功能，可以通过U盘拖拽方式传输固件文件，无需PC即可独立完成芯片烧录工作。

## 核心特性

- 🚀 **即插即用**: 免驱动，插入即可使用
- 📂 **拖拽式操作**: 如同普通U盘，直接拖拽.bin文件
- 🔌 **离线工作**: 无需PC连接，独立完成烧录任务
- 💡 **智能提示**: LED和声音状态反馈
- 📱 **跨平台可用**: 支持Windows、macOS、Android端

## 硬件架构

### 主控芯片
- **MCU**: STM32F103系列（ARM Cortex-M3）
- **存储**: 外部SPI Flash (16MB)
- **接口**: USB 2.0 Full Speed
- **调试**: SWD接口

### GPIO资源分配表

| GPIO  | 外设         | 功能             | 备注                |
| ----- | ------------ | ---------------- | ------------------- |
| PA1   | GOIO_OUT     | LED_Y（黄灯）     | TIM2_CH2           |
| PA2   | GOIO_OUT     | LED_R（红灯）     | TIM2_CH3           |
| PA4   | GOIO_OUT     | FLASH_CS         | SPI Flash片选      |
| PA5   | SPI1_SCK     | FLASH_SCK        | SPI时钟            |
| PA6   | SPI1_MISO    | FLASH_MISO       | SPI主入从出        |
| PA7   | SPI1_MOSI    | FLASH_MOSI       | SPI主出从入        |
| PB0   | GOIO_OUT     | SWD-RST          | 目标芯片复位       |
| PB1   | TIM3_CH4     | BEEP             | 蜂鸣器             |
| PB12  | GOIO_OUT     | SWD-SDIO-OUT     | 通过电阻接到PB14   |
| PB13  | GOIO_OUT     | SWD-SCK          | SWD时钟            |
| PB14  | GOIO_IN      | SWD-SDIO-IN      | SWD数据输入        |
| PA8   | GOIO_IN      | Key              | 用户按键           |
| PA11  | USB_DM       | USB              | USB数据负          |
| PA12  | USB_DP       | USB              | USB数据正          |

## 软件架构

### 目录结构
```
OfflineBurner-main/
├── Arithmetic/           # 核心算法
│   ├── algo/            # Flash烧录算法
│   ├── SWD/            # SWD调试接口
│   ├── HID/            # USB HID模式
│   ├── MSC/            # USB Mass Storage模式
│   ├── VCP/            # USB Virtual COM模式
│   ├── BurnerConfig.c  # 配置管理
│   └── Tool.c          # 工具函数
├── Board/              # 板级驱动
│   ├── led.c/h         # LED控制
│   ├── Key.c/h         # 按键处理
│   ├── SPI_Flash.c/h   # SPI Flash驱动
│   └── buzzer.c/h      # 蜂鸣器控制
├── Task/               # 任务模块
│   ├── Task_Burner.c/h # 烧录任务
│   ├── Task_Key.c/h    # 按键任务
│   ├── Task_Led.c/h    # LED任务
│   └── Task_USB.c/h    # USB任务
├── User/               # 用户代码
│   ├── main.c          # 主函数
│   └── stm32f10x_it.c/h # 中断服务
├── Library/            # 第三方库
│   ├── CMSIS/          # ARM CMSIS
│   ├── FatFS/          # FAT文件系统
│   └── cJSON/          # JSON解析
└── Project/            # IAR项目文件
```

### 任务调度系统
采用简单的协作式任务调度，在main.c中实现：

```c
TaskUnti_t TaskList[] = {
    {TaskNull, 10},       // 空任务
    {LED_Task, 50},       // LED任务（每50ms执行）
    {Key_Task, 10},       // 按键任务（每10ms执行）
    {Burner_Task, 100},   // 烧录任务（每100ms执行）
    {USB_Task, 100},      // USB任务（每100ms执行）
};
```

### 烧录状态机
在`Task_Burner.c`中定义了完整的烧录状态机：

1. **BURNER_STATE_IDLE** - 空闲状态
2. **BURNER_STATE_READY** - 准备就绪
3. **BURNER_STATE_START** - 开始烧录
4. **BURNER_STATE_RUNNING** - 正在烧录
5. **BURNER_STATE_FINISH** - 烧录完成
6. **BURNER_STATE_LOCK** - 锁定状态（USB操作中）

### SWD调试接口
- 实现完整的SWD协议（Serial Wire Debug）
- 支持JTAG到SWD的转换
- 提供内存读写、寄存器访问、Flash系统调用
- 支持目标芯片复位和调试状态控制

## 烧录算法支持

### 支持的芯片系列
- **STM32F0xx系列**: F03x, F04x, F05x, F07x, F09x
- **STM32F1xx系列**: F10x_LD, F10x_MD, F10x_HD, F10x_XL
- **STM32F2xx系列**: F2xx
- **STM32F3xx系列**: F3xx
- **STM32F4xx系列**: F405/415, F407/417, F40x/41x, F42x/43x

### 算法数据结构
```c
typedef struct {
    const uint16_t DevId;           // 设备ID (12位)
    const char*    Name;            // 设备名称
    const uint32_t FlashSizeAddr;   // Flash大小寄存器地址
    const uint16_t FlashSize[2];    // Flash大小范围
    const program_target_t* prog_flash;  // Flash编程算法
    const program_target_t* prog_opt;    // 选项字编程算法
} FlashBlobList_t;
```

### 芯片识别机制
1. **读取DBGMCU_IDCODE寄存器**：识别芯片系列
2. **读取Flash大小寄存器**：确定具体型号和容量
3. **匹配算法列表**：根据ID和Flash大小选择对应算法

| 芯片系列 | DBGMCU_IDCODE | Flash大小寄存器地址 |
|---------|--------------|-------------------|
| STM32F0/F3 | 0x1FFFF7CC | 0x1FFFF7CC |
| STM32F1    | 0x1FFFF7E0 | 0x1FFFF7E0 |
| STM32F2/F4 | 0x1FFF7A22 | 0x1FFF7A22 |

## 烧录工作流程

### 1. U盘模式挂载
1. 长按按键直至蜂鸣器长鸣
2. 烧录器作为U盘出现在电脑上
3. 可看到自动生成的配置文件`config.json`

### 2. 固件传输
1. 将目标程序.bin文件拖入U盘根目录
2. 文件名不能使用中文字符
3. 每次只能放入一个.bin文件

### 3. 固件处理
1. 再次单击按键或重新上电
2. 红绿指示灯交替闪烁（正在处理文件）
3. 程序文件从U盘复制到内部SPI Flash
4. 处理完成后自动删除U盘中的文件（防泄露）
5. 绿灯500ms周期闪烁表示处理完成

### 4. 目标连接与烧录
1. 通过SWD接口连接目标STM32芯片
2. 自动检测目标板连接
3. 自动触发烧录（autoBurn=1时）
4. 或手动按键触发烧录

### 5. 烧录过程
1. 蜂鸣器短鸣一声（开始烧录）
2. 绿灯闪烁（正在烧录）
3. 再次短鸣（烧录完成）
4. 红灯常亮+长鸣（烧录失败）

## 配置文件系统

### 配置文件位置
烧录器会在U盘根目录自动生成`config.json`：
```json
{
  "file": "",
  "version": "0.11",
  "autoBurn": 1,           // 自动烧录：1=启用，0=禁用
  "chipErase": 0,          // 全片擦除：1=启用，0=禁用
  "readProtection": 0,     // 读保护：1=启用，0=禁用
  "autoRun": 1,            // 自动运行：1=启用，0=禁用
  "verify": 0,             // 校验：1=启用，0=禁用
  "flashAddr": "0x08000000" // 烧录地址
}
```

### 配置管理函数
- `BurnerConfig()`: 读取/保存配置
- `SPI_FLASH_Read()`: 从SPI Flash读取文件
- `SPI_FLASH_Write()`: 写入文件到SPI Flash

## 状态指示系统

### LED指示灯状态
- 🟢 **绿灯呼吸**: U盘模式已挂载
- 🔴 **红灯闪烁**: 正在处理文件
- 🟢🔴 **红绿交替闪烁**: 加载固件中
- 🟢 **绿灯闪烁**: 正在烧录
- 🟢 **绿灯500ms周期闪烁**: 设备空闲/处理完成
- 🔴 **红灯常亮**: 编程失败（同时蜂鸣器长鸣）

### 蜂鸣器提示音
- 🔊 **短鸣一声**: 开始烧录
- 🔊 **再次短鸣**: 烧录完成
- 🔊 **长鸣**: 编程失败
- 🔊 **超短鸣**: 识别到目标板（非自动烧录模式）

## USB接口模式

### 1. HID模式（Human Interface Device）
- 用于调试和配置
- 位于`Arithmetic/HID/`目录
- 包含USB描述符和端点配置

### 2. MSC模式（Mass Storage Class）
- U盘模式，支持文件拖拽
- 位于`Arithmetic/MSC/`目录
- 实现FAT文件系统访问

### 3. VCP模式（Virtual COM Port）
- 虚拟串口通信
- 位于`Arithmetic/VCP/`目录
- 提供串口调试功能

## 错误处理机制

### 错误码定义（BURNER_ERROR_*）
- **BURNER_ERROR_NONE**: 无错误
- **BURNER_ERROR_BUFFER**: 缓存分配失败
- **BURNER_ERROR_INIT**: SWD初始化失败
- **BURNER_ERROR_READ_FAIL**: 读取失败
- **BURNER_ERROR_CHIP_UNKNOWN**: 未知芯片
- **BURNER_ERROR_OPT_INIT**: 选项字初始化失败
- **BURNER_ERROR_OPT_ERASE**: 选项字擦除失败
- **BURNER_ERROR_FLASH_SIZE**: Flash大小读取失败
- **BURNER_ERROR_FLASH_ALGO**: Flash算法错误
- **BURNER_ERROR_FLASH_INIT**: Flash初始化失败
- **BURNER_ERROR_FLASH_ERASE**: Flash擦除失败
- **BURNER_ERROR_FLASH_PROGRAM**: Flash编程失败
- **BURNER_ERROR_FLASH_VERIFY**: Flash校验失败
- **BURNER_ERROR_OTP_SETRDP**: 读保护设置失败

### 重试机制
- 最多重试`BURNER_RETRY_COUNT`次
- 记录每次错误到`ErrorList`数组
- 特定错误（如缓存分配失败）不重试

## 烧录器固件升级

### 升级步骤
1. 在编程器U盘中创建`firmware`文件夹
2. 将新固件.bin文件放入`firmware`文件夹
3. 重新上电，等待绿色指示灯500ms周期闪烁
4. 升级完成

### 注意事项
- 升级过程中红灯闪烁属正常现象
- 严禁在升级过程中断电，否则设备变砖
- 升级成功后自动删除固件文件

## 开发环境配置

### 必需工具
- **IDE**: IAR Embedded Workbench for ARM
- **调试器**: J-Link 或 ST-Link
- **Python**: Python 3.x（用于构建脚本）

### 编译流程
1. 执行初始化脚本：`./Script/init.bat`
2. 先编译Bootloader配置
3. 再编译主程序（Debug/Release）
4. Python脚本自动合并Bootloader和主程序固件

### IAR项目文件
- `Project.eww`: 工作空间文件
- `Project.ewp`: 项目文件
- `Project.ewd`: 调试配置
- `stm32f103xB.icf`: IAR链接器配置文件

## 添加新芯片支持

### 步骤1：准备烧录算法
1. 参考[编程算法项目](https://gitee.com/sunny-tipsy/OfflineBurnerAlgo.git)
2. 编译生成对应的.c算法文件

### 步骤2：添加算法到工程
1. 将算法.c文件添加到`Arithmetic/algo/`目录
2. 修改`Arithmetic/algo/flash_blob.c`
3. 添加新的芯片定义到`FlashBlobList[]`数组

### 步骤3：配置芯片参数
```c
{
    .DevId         = 0xXXX,          // 新芯片的设备ID
    .Name          = "NewChipName",  // 芯片名称
    .FlashSizeAddr = 0xXXXXXXXX,     // Flash大小寄存器地址
    .FlashSize     = {最小容量, 最大容量}, // Flash容量范围(KB)
    .prog_flash    = &新芯片_Flash算法,  // Flash编程算法
    .prog_opt      = &新芯片_OPT算法,    // 选项字节算法
}
```

### 步骤4：验证功能
1. 重新编译项目
2. 测试新芯片的识别和烧录功能
3. 更新`supported.txt`支持列表文件

## 关键API接口

### SWD主机接口（SWD_host.h）
- `swd_init_debug()`: 初始化SWD调试接口
- `swd_read_idcode()`: 读取芯片ID代码
- `swd_read_memory()`: 读取内存数据
- `swd_write_memory()`: 写入内存数据
- `swd_set_target_reset()`: 设置目标复位

### Flash算法接口（flash_blob.h）
- `FlashBlob_Get()`: 根据ID和Flash大小获取算法
- `target_flash_init()`: 初始化Flash编程
- `target_flash_uninit()`: 反初始化Flash编程
- `target_flash_erase_chip()`: 全片擦除
- `target_flash_erase_sector()`: 扇区擦除
- `target_flash_program_page()`: 编程页面
- `target_flash_set_rdp()`: 设置读保护

### 配置管理接口（BurnerConfig.h）
- `BurnerConfig()`: 初始化烧录配置
- `BurnerConfigInfo`: 全局配置结构体

## 性能参数

### 烧录速度
- **下载速度**: 约50KB/s（不含擦除时间）
- **芯片擦除时间**: 约15秒（STM32F407）
- **程序下载时间**: 约15秒（800KB程序）
- **总计用时**: 约30秒（800KB程序）

### 资源使用
- **缓冲区大小**: 1024字节（CONFIG_BUFFER_SIZE）
- **SPI Flash地址**: 
  - 文件存储地址：`BurnerConfigInfo.FileAddress`
  - 烧录目标地址：`BurnerConfigInfo.FlashAddress`
  - 校验地址：`SPI_FLASH_VERIFY_ADDRESS`

## 扩展蓝牙芯片烧录的考虑

### 架构适应性分析
1. **任务调度系统**：现有的协作式任务调度可以扩展新任务
2. **配置管理**：现有的JSON配置系统可以添加蓝牙相关参数
3. **状态指示**：LED和蜂鸣器系统可复用
4. **错误处理**：现有的错误处理机制可扩展

### 需要新增的模块
1. **蓝牙通信接口**：可能需要UART或SPI接口
2. **蓝牙协议栈**：实现蓝牙芯片的通信协议
3. **蓝牙烧录算法**：针对特定蓝牙芯片的烧录流程
4. **配置扩展**：在config.json中添加蓝牙相关参数

### 硬件接口考虑
根据现有资源分配表，可用的GPIO：
- 剩余的GPIO引脚可用于蓝牙通信
- 可能需要新增外设接口（UART/SPI/I2C）
- 考虑电源管理和复位控制

### 软件架构调整
1. 新增`Task_Bluetooth.c/h`任务模块
2. 扩展`BurnerConfig`结构体
3. 添加蓝牙芯片识别机制
4. 实现蓝牙烧录状态机

## 使用注意事项

### 安全注意事项
1. **升级安全**：设备升级过程中严禁断电
2. **文件限制**：只能放入一个.bin文件
3. **命名规范**：文件名不可使用中文字符
4. **烧录流程**：等待文件处理完成后再连接目标

### 故障排查
1. **无法识别U盘**：检查USB连接，长按按键进入U盘模式
2. **烧录失败**：检查目标板连接，SWD线序是否正确
3. **指示灯异常**：参考状态指示表判断问题
4. **配置文件错误**：删除config.json重新生成

## 参考资料

### 项目链接
- **软件开源**: [Gitee](https://gitee.com/sunny-tipsy/OfflineBurner)
- **硬件开源**: [立创开源硬件平台](https://oshwhub.com/xiaoxunweixun/burner)

### 相关文档
- STM32F103参考手册
- SWD调试协议规范
- USB MSC类规范
- FAT文件系统文档

---

**文档版本**: 1.0  
**更新日期**: 2026年6月3日  
**适用项目**: OfflineBurner USB烧录器  
**创建目的**: 为扩展蓝牙芯片烧录功能提供参考架构