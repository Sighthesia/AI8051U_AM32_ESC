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
deviceInfo '4' '7' '1' 0x16 0x35 0x06 0x06 0x03 0x30
           ^^^^^^^ ^^  ^^  ^^^^^ ^^^^^ ^^^^^ ^^^^^
           标识   pin flash   固定   固定  协议  结束
                 码   大小          量    量   v3
           0x16 = P1.6, 0x35 = 64KB
length          28
address_shift   0
firmware_start  0x1000
filename_start  0xF7E0
eeprom_start    0xF800
tune_start      0xF830
```

固件侧 `app/Src/main.c` 的 `checkDeviceInfo()` 会读这张表来定位 EEPROM 区。

## 刷写流程

1. **先烧 Bootloader**（用 STC-ISP / STC-LINK，走 P3.0/P3.1 的 ISP 通道）

   ```
   cd bootloader
   export WINEPREFIX=~/.local/share/c251-wine
   wine "$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/uVision.com" \
        -b AM32_Bootloader_AI8051U.uvproj -t AM32 -o /tmp/uv4-bl.log
   ```

   产物 `Objects/AM32_Bootloader_AI8051U.hex`。

2. **Esc Configurator 连线**：`CN3.1 (CTRL_TX)` / `CN3.2 (CTRL_RX)` / GND
   接 USB-TTL 适配器，19200 8N1。

3. **首次连接会提示 `No EEPROM`** —— 这是 `jump()` 里
   `CHECK_EEPROM_BEFORE_JUMP` 的预期行为：EEPROM 首字节还是 0xFF，
   说明配置工具还没下发过参数。点 **Send Default Settings** 写入后再连。

4. **刷固件**：`app/Objects/AM32_AI8051U.hex` 的首行地址是 `0000`，
   需要按 `app/README.md` 的说明改成 `1000`（起始地址 + 校验和），
   再从 Configurator 的 **Flash Firmware** 页加载。

## 关键设计说明

### 单线通信
只用 P1.6，通过 GPIO 方向切换实现收发；P1.7 在 Bootloader 阶段完全不驱动
（固件运行后 P1.6/P1.7 才是控制串口 RX/TX，Bootloader 抢占是设计意图）。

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
板上 U1/U5 两颗 MCU 的控制口并联（各串 100Ω RX / 33Ω+BAT54 TX）。
**协议层不做任何广播特调**，仅依赖电阻隔离（`PIN_CODE` 仍是 0x16，
不做节点地址区分）。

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
