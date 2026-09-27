# AM32 Bootloader for AI8051U

AM32 官方 Bootloader（`BOOTLOADER_VERSION 19`）的 AI8051U 移植。

- 上游蓝本：[am32-firmware/AM32-bootloader](https://github.com/am32-firmware/AM32-bootloader)
- C251 移植蓝本：[Icey7122/AM32_Bootloader_AI8051U](https://github.com/Icey7122/AM32_Bootloader_AI8051U)
- 目标硬件：AI8051U-34K64-QFN48，64KB Flash
- 引脚依据：`docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel`

## 目标板信息

| 项 | 值 |
| --- | --- |
| 通信脚 | **P1.6**（单线收发切换，19200 8N1） |
| Flash 基址 | `0xFF0000` |
| 固件起点 | `0xFF0000 + 0x1000` = `0xFF1000` |
| EEPROM 区 | `0xFF0000 + 0xF800` = `0xFFF800`，1024 字节 |
| devinfo 页 | `0xFF0000 + 0x1000 - 32` = `0xFF0FE0` |
| Bootloader 自身 | 占用 `0xFF0000` 起的 4KB（实际用量约 3.2KB） |

### devinfo 内容（Esc Configurator 用它识别板子）

```
magic1     0x5925E3DA
magic2     0x4EB863D9
deviceInfo '4' '7' '1' 0x30 0x35 0x06 0x06 0x03 0x30
           ^^^^^^^ ^^  ^^  ^^^^^ ^^^^^ ^^^^^ ^^^^^
           标识   pin flash   固定   固定  协议  结束
                 码   大小          量    量   v3
           0x30 = P3.0, 0x35 = 64KB
length          28
address_shift   0
firmware_start  0x1000
filename_start  0xF7E0
eeprom_start    0xF800
tune_start      0xF830
```

固件侧 `app/Src/main.c` 的 `checkDeviceInfo()` 会读这张表来定位 EEPROM 区。

## 刷写流程

Bootloader 的单线通信脚是 **P3.0**（网表 `RXD_1` / U1.6，排针 `U4.3`），
不是控制总线上的 P1.6。**刷固件接 U4/U8 排针，不接 CN3。**

1. **先烧 Bootloader**（串口 ISP，走 P3.0/P3.1 的 U4 排针）

   ```
   cd bootloader
   export WINEPREFIX=~/.local/share/c251-wine
   wine "$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com" \
        -b AM32_Bootloader_AI8051U.uvproj -t AM32 -o /tmp/uv4-bl.log
   ```

   产物 `Objects/AM32_Bootloader_AI8051U.hex`，Linux 上用：

   ```
   tools/setup-stcgal.sh                    # 装带 AI8051U 支持的 stcgal
   PROTO=stc8d tools/flash-bootloader.sh /dev/ttyACM0
   ```

   注意 STC 的 BSL 只在上电复位时激活：命令会停在
   `Waiting for MCU, please cycle power:`，此时给板子断电再上电。

2. **Esc Configurator 连线**：`U4.3 (RXD_1 / P3.0)` / GND，
   19200 8N1。单线收发，只需 TX 一个方向能到 MCU。
   两颗 MCU 各接自己的排针（U4→U1、U8→U5），**一次只接一路**。

3. **首次连接会提示 `No EEPROM`** —— 这是 `jump()` 里
   `CHECK_EEPROM_BEFORE_JUMP` 的预期行为：EEPROM 首字节还是 0xFF，
   说明配置工具还没下发过参数。点 **Send Default Settings** 写入后再连。

4. **刷固件**：`app/Objects/AM32_AI8051U.hex` 的首行地址是 `0000`，
   需要按 `app/README.md` 的说明改成 `1000`（起始地址 + 校验和），
   再从 Configurator 的 **Flash Firmware** 页加载。

## 关键设计说明

### 通信脚为什么是 P3.0 而不是 P1.6

网表上 `CTRL_RX`（CN3.2）是**两路共享总线**，经 R1、R3 分别到
`U1.3(P1.6)` 和 `U5.3(P1.6)`。而 AM32 的 4-way bootloader 协议
**没有节点寻址**：从 CN3 发一条刷写命令，两颗 MCU 的 bootloader 都会应答，
RX 上两路数据叠加 —— 刷固机必然碰撞，一次只能接一路。

改到 P3.0 后，每颗 MCU 有独立的 ISP 排针，刷写路径完全不碰共享总线。

技术上可行是因为 Bootloader 跑在固件之前：此时 UART1 还在复位默认的
P3.0/P3.1（固件的重映射 `P_SW1 |= 0x80` 要到 `UART1_Init()` 才生效），
而 Bootloader 从不初始化 UART1，这个脚完全空闲。跳过固件后 P3.0 也不再被占用。

### 参数读写不走 Esc Configurator

Bootloader 说的是标准 AM32 4-way 协议，所以 Configurator 的
**Flash Firmware** 页可用。

但**运行中的固件**用的是 `app/Src/esc_protocol.c` 里的自定义协议
（`0xA5 0x5A` + 节点地址 + 命令 + CRC16），**不是 AM32 协议**，
所以 Configurator 的**参数页对这块板子不工作**。参数读写需要一个
配套的小工具。

这个自定义协议带节点寻址（地址 0 = 广播 STOP，1/2 = 指定节点）
和 100ms 租约 + arming 时序，比 AM32 那个无寻址的协议更适合多电调总线。

### 单线通信
只用 P3.0，通过 GPIO 方向切换实现收发（`setTransmit()` / `setReceive()`）；
P3.1 在 Bootloader 阶段完全不驱动。P1.6/P1.7 只在固件运行后才是控制串口
RX/TX —— 两条通路此时互不重叠。

### 刷写期间功率级安全
`bl_board_init()` 在跳转前强制：

- **P3.5（DRV8320 EN）拉低** —— 栅极驱动关断
- **P3.3（nFAULT）输入上拉** —— 开漏
- **P0.0–P0.5（三相 PWM）高阻输入** —— 绝不驱动

### 时钟
`bl_clock_config()` 与固件 `configSystemClock()` 保持一致：用 STC 内部
48MHz IRC（`IRC48MCR`）经 `MCLKOCR` 分频得到 40MHz MCLK。板上虽然有
40MHz 外部晶振（X1），但固件与参考移植都走内部 IRC，Bootloader 沿用同一
配置，保证位同步时基一致，也不受 ISP 烧录时时钟源设置影响。

微秒计时用 **T3**，1T 模式、`TM3PS = 39`，即 1 计 = 1µs。

### 跳转校验
`jump()` 依次检查：

1. EEPROM 首字节 == `0x01`（配置工具已下发参数）
2. 应用首字节 == `0x02`（C251 的 LJMP opcode）

只校验 opcode，不反推 LJMP 跳转目标 —— C251 的 LJMP 操作数是 16 位段内地址，
在 `0xFF0000` 起的 >64KB flash 映射下语义与 8051 原生 16 位 CODE 空间不等价，
推错一次就会直接挡住启动。

### 双 MCU 在同一总线
板上 U1/U5 两颗 MCU 的**控制口**并联（各串 100Ω RX / 33Ω+BAT54 TX），
网络名 `CTRL_RX` / `CTRL_TX`，走 CN3。

- **运行固件**（油门/参数，自定义 `esc_protocol`）：**协议层不做广播特调**，
  仅依赖电阻隔离。
- **Bootloader**（刷固件，标准 AM32 4-way）：AM32 那个协议**没有节点寻址**，
  所以**不能**走共享总线 —— 已改到各路独立的 P3.0 排针（U4 / U8），
  一次只接一路。

> 注：运行固件那边的协议其实**带**节点寻址（地址 0/1/2）和 100ms 租约，
> 只是当前只实现了控制类命令，参数命令待补。


## C251 移植踩过的坑

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `error C25: syntax error near '['` | 形参名 `data` 撞上 C251 存储类关键字 | 改名 `dat` |
| `error C143: initializer is not a constant` | 静态初始化里不接受 `sizeof` | 显式写 `DEVINFO_LENGTH 28` |
| `error C53: redefinition of 'T3H'` | `bl_timer_reset` 宏与同名函数冲突 | 宏改成函数 |
| `error C100: left operand must be l-value` | 「块宏 + 结尾分号」C251 不接受；`gpio_clear(port,掩码)` 传错了 | `bl_board_init` 改函数；`gpio_clear` 传 sbit 名 `P35` |
| `error C88: invalid left operand type` | `gpio_read()` 展开成 `sbit`，不能直接移位 | 先 `(int)` 转换再移位 |
| `error C25: syntax error near 'int'` | C90 不允许语句后声明 | 变量提到块首 |

## 目录结构

```
bootloader/
├── Inc/                    version.h / nstdbool.h / nstdint.h
├── MCU/8051U/
│   ├── Inc/                main.h（端口模式宏）/ blutil.h / eeprom.h
│   ├── Src/                eeprom.c（IAP 烧写）/ isr.asm（中断向量）
│   └── Lib/                AI8051U_32_MDU32.LIB / AI8051U_32_TFPU.LIB
├── bootloader/main.c       协议主逻辑
└── AM32_Bootloader_AI8051U.uvproj
```
