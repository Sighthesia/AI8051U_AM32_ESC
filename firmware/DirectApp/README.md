# AI8051U Direct App (无 bootloader 直启固件)

参考来源：
- https://github.com/Icey7122/AM32_AI8051U
- https://github.com/am32-firmware/AM32

面向 `ref/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel` 这块双路 BLDC 电调板的
AI8051U 固件目标：**上电即运行（reset vector = 0），不经过 AM32 bootloader，不使用
`0xFF1000` 应用重定位**。

本目录是该目标的“板级适配 + 安全闸门 + 验证记录”集合。固件源码仍在 `../`（`firmware/`）
树内，只有 `firmware/DirectApp/` 下的工程文件与本 README 属于本目标独有内容。

- 工程文件：`AI8051U_DirectApp.uvproj`（Keil uVision / MCS-251，C251）
- 板级定义唯一入口：`../Inc/targets.h`（`AI8051U_DIRECT_APP` + `HARDWARE_GROUP_AI8051U_DIRECT`）
- 安全闸门：`../Inc/direct_app.h`、`../Src/direct_app.c`
- 静态自检：`python3 tools/verify_direct_app.py`
- **台架运行模式（可选、默认关闭）**：`BENCHRUN.md`、`../Src/bench_run.c`。
  该模式会真正驱动电桥（上电蜂鸣 + 自动解锁 + 开环/闭环 + 永不停机），
  只能无桨限流台架使用；默认 `DirectApp` target 不含它。

---

## 1. 当前状态（重要）

**本固件默认禁止电机输出。** 这不是文档提示，而是编译期 + 运行期硬闸门：

| 层 | 机制 | 位置 |
|---|---|---|
| 1 | `DIRECT_APP_MOTOR_ENABLE_ACK` 默认为 0 | `../Inc/direct_app.h` |
| 2 | B1..B5 每个阻塞项独立开关；B1 已通过上机判定并置 1，B2..B5 仍为“未关闭” | `../Inc/direct_app.h` |
| 3 | `main()` 判定未放行后进入 `directAppSafeIdleLoop()`，**永不返回** | `../Src/main.c` |
| 4 | 安全态下关闭 20 kHz 中断 ⇒ `armed` 永远无法置 1 | `direct_app.c` |
| 5 | 只有 `directAppEnableDriver()` 能拉高 DRIVER ENABLE，且它先查闸门 | `direct_app.c` |
| 6 | 20 kHz 中 `armed` 赋值点也复查闸门与 nFAULT | `../Src/main.c` |

默认（闸门关闭）行为：

- 6 个栅极驱动输入 P0.0–P0.5 = 推挽输出**低电平**（不依赖 PWM 外设，见 §5.2）；
- DRV8320H `ENABLE`（P3.5）= 低电平（板上另有 R17 10k 下拉）；
- PWM 外设 `ENO=0`、`CCER=0`、`CR1` 停止、`MOE=0`、`OISR=0`；
- 比较器 `CMPEN=0`、`CMPOE=0`，比较器中断在源头屏蔽（`CMPCR1.PIE=NIE=0`、`CMPIF=0`）且 `P4INTE` 屏蔽；
- 换相定时器中断 `ET0=0`、20 kHz 中断 `IE2.6=0`、UART1 接收 DMA 停止；
- DMA 路径在 Keil map 未确认前保持禁用：Direct App 不启动 ADC DMA、UART1 RX/TX DMA 与遥测 UART 初始化；安全待机循环因此只重置安全输出、喂狗、翻转 P4.1 状态灯，ADC/遥测代码保留但不会运行（待 DMA 地址确认后恢复）；
- P4.1 = LED1 心跳：2 Hz 方波（每 250 ms 翻转，TMR3 时基，见 §5.6），用于确认 MCU 存活。

另有一个**默认关闭的上机探针构建** `DIRECT_APP_B1_PROBE=1`（见 §6 B1）：它只为了判定
“比较器负端能否看到虚拟中性点”，仍然是电桥全关、永不放行电机，因此不属于“输出能力”。

**未达成的能力一律不声明**：DShot、PWM 油门捕获、CN3 配置协议、过流/过压/温度保护、
有感/无感闭环运行、可飞。见 §7。

---

## 2. 引脚与通道映射（依据网表）

器件：U1 = AI8051U-34K64-QFN48（ESC1），U5 = 同型号（ESC2）。下表为 U1，U5 对称。

| U1 pin | 端口 | 板上网络 | 用途 | 固件配置 |
|---|---|---|---|---|
| 40 | P0.0 | `AIN_H_1` | A 相高侧栅极输入 | PWMA ch1P，`PWMA_PS=0x55` |
| 39 | P0.1 | `AIN_L_1` | A 相低侧栅极输入 | ch1N |
| 38 | P0.2 | `BIN_H_1` | B 相高侧 | ch2P |
| 37 | P0.3 | `BIN_L_1` | B 相低侧 | ch2N |
| 36 | P0.4 | `CIN_H_1` | C 相高侧 | ch3P |
| 35 | P0.5 | `CIN_L_1` | C 相低侧 | ch3N |
| 34 | P0.6 | `ADC_I_1` → INA180A2 输出 | 母线低侧电流 | **ADC14**（AIN） |
| 43 | P1.0 | `ADC_VBUS_1`（R5 33k / R6 4.7k / R33 1k / C13 100nF） | 电池电压 | **ADC0**（AIN） |
| 3 | P1.6 | `CTRL_RX`（R1 100R，与 U5 共线） | CN3 控制总线收 | 高阻输入，**不动** |
| 4 | P1.7 | `CTRL_TX`（R2 33R + D1 二极管，与 U5 共线） | CN3 控制总线发 | 高阻输入，**不动** |
| 6 | P3.0 | `RXD_1` → 排针 U4.3 | UART1 收（唯二可用信号脚） | UART1 |
| 8 | P3.1 | `TXD_1` → 排针 U4.4 | UART1 TX | Direct App 默认不启动 TX DMA |
| 10 | P3.3 | `nFAULT_1`（R16 10k 上拉到 5V） | DRV8320H 故障（低有效） | 高阻输入，轮询 |
| 12 | P3.5 | `ENABLE_1`（R17 10k 下拉到 GND） | DRV8320H 使能 | 推挽输出，安全态为 0 |
| 14 | P3.7 | 未在网表中连接（unused） | 不使用 | 高阻输入，不驱动 |
| 15/16 | P5.6/P5.7 | `OSC_OUT/OSC_IN` + X1 40 MHz | 外部晶振 | **本固件不使用**（见 B2） |
| 24 | P5.0 | `C_BMEF_1` | C 相 BEMF（分压 33k/4.7k） | 比较器正端 CMPPS=1（仅在闸门放行后启用，现行映射见 §6 B1）；AI8051U 上 **不是** ADC 通道 |
| 25 | P5.1 | `B_BMEF_1` | B 相 BEMF（分压 33k/4.7k） | 比较器正端 CMPPS=2（仅在闸门放行后启用，现行映射见 §6 B1）；**不是** ADC 通道 |
| 30 | P4.5 | `V_NEUTRAL_1`（R13/R14/R15 10k 星形，合成自三相分压节点） | 虚拟中性点 | 该 pin 同时提供 **P4.4 = 比较器负端 CMP-**（CMP- 固定为 P4.4），见 B1 与 §4.1.2；比较器只在运行期闸门放行后才使能（B1 已关闭，但 B2..B5 未关闭时不会执行到那里） |
| 31 | P4.1 | `CMP_O_1` → LED1 + R25 1k（LED 另一端经 R25 到 GND） | 比较器输出/指示灯 | **始终**作状态灯（推挽输出，高=亮）：`CMPOE` 恒为 0，比较器输出不驱动该脚；P4.1 口中断（向量 41）在 C251 中不可编码、全生命周期屏蔽（§4.1.2） |
| 32 | P4.6 | `A_BMEF_1`（分压 33k/4.7k） | A 相 BEMF | 比较器正端 CMPPS=0（仅在闸门放行后启用，现行映射见 §6 B1）；**不是** ADC 通道 |
| 29 | UCAP | 无外部电容（USB 不用，允许） | — | — |
| 41 | Vcc | 5V | ADC 参考 | — |
| 17/49 | GND | GND | — | — |

参考移植（`ref/Icey7122_AM32_AI8051U`）的映射错误，本目标已修正：

1. `VOLTAGE_ADC_PIN 2 / CURRENT_ADC_PIN 1` + `CH7/CH6`：采样的是 P1.7/P1.6，
   与本板 P1.0/P0.6 采样网络不符，并会把 CN3 共线脚设为模拟输入。参考代码使用
   扫描槽位编号 1/2；本目标改用显式的零基槽位 0/1，并计划用槽内通道号自检。
2. `INPUT_PIN = P1.1`：板上未连接；P1.1 不能作为油门输入使用。
3. `EXIT3_Init()` 把 P3.7 配成推挽输出并置 1：P3.7 在网表中未连接；Direct App
   保持其高阻，不把 P3.7 误认为 GND。
4. `checkDeviceInfo()` 从 `0xFF1000-32` 读 bootloader 魔数并据此改 `eeprom_address`：
   直启固件没有 bootloader，已删除。

---

## 3. ADC 配置与换算（均**未标定**，当前 Direct App **不运行**）

> **当前编译目标不启动 ADC DMA**：`initCorePeripherals()` 中 `UN_UART_Init()` /
> `ADC_Init()` / `telem_UART_Init()` 均被 `#ifndef AI8051U_DIRECT_APP` 跳过，
> `directAppSafeIdleLoop()` 不读 ADC DMA、不发遥测。下列 ADC 配置、缓冲布局与
> 换算公式仅作为后续恢复 DMA 路径时的参考保留；须由 Keil map、C251 pointer/link map
> 与 STC DMA 手册共同确认 XDATA/DMA 地址映射后才可恢复。运行期唯一 bringup 可观测为
> P4.1 状态灯与看门狗。

> **2026-12 台架实测（本板）**：ADC 改为**软件单次转换**（`ADC_readChannel()`），
> 不再使用 DMA 求平均——DMA 缓冲区布局与手册对不上（通道号出现在三个不同偏移，
> 平均值与转换数据不符），两个慢变量不值得继续逆向。
>
> 台架实测结果（2026-12，node 3）：电压遥测 **25.65 V**（电源 25.2 V，差 1.8%
> 来自分压电阻公差）、电流 **0.000 A**（停转）、其余五个未带 ADC 的节点读 0。
> 至此电压/电流采样链路打通。
>
> 已核实的事实：
> - **AVcc ≈ 5.08 V**（通道 15 内部 1.19 V 基准读 969 / 60<<4），因此公式里的
>   `3300` 会让电压/电流**低估 1.52 倍**；已改用 `TARGET_AVCC_MV`。
> - ADC 内核与引脚通路正常：P1.6/P1.7（总线 RX/TX）实测读 167/164（≈3.3 V）。
> - 通道切换后**第一次转换必须丢弃**：采样保持电容残留上一通道的电荷，否则
>   紧跟 0 V 电流通道之后读 VBUS 会读到 0.4 V（曾报 4.00 V / 3.00 V）。
> - 换算必须**先扩到 32 位再乘**：C251 的 `int` 是 16 位，`2592 × 5080` 会回绕，
>   曾把 25.8 V 报成 0.05 V。
> - （历史）P1.0 曾读到 0 而分压中点实测 3.15 V，是 R33(1k) 到 U1.43 之间开路，
>   已修；固件侧当时无解。

- 通道：VBUS = CH0（P1.0），电流 = CH14（P0.6）。
  `DMA_ADC_CHSW0 = 0x01`，`DMA_ADC_CHSW1 = 0x40`。
- 每通道 64 次转换求平均：`DMA_ADC_CFG2 = 0x0D`（`CVTIMESEL = 0b1101`）。
- 缓冲布局（手册 33.4.10）：每通道 `2n+4 = 132` 字节，`n = 64`：

  ```
  +0      .. +127 : 64 个原始转换结果（高字节在前）
  +128            : 该槽位的 ADC 通道号
  +129            : 平均值余数
  +130 / +131     : 平均值（高/低字节）
  ```

  通道按通道号升序入槽，故 VBUS 在槽 0、电流在槽 1；平均值取该槽最后一个
  `uint16_t`（宏 `ADC_CH_AVG_WORD(idx)`）。`ADC_DMA_Callback()` 用槽内通道号
  自检（`adc_layout_ok`），槽位与映射不符时**不更新**电压/电流值。

- 电池电压（`../Src/main.c`、`direct_app.c` 同一表达式，单位 10 mV）：
  `battery_voltage = (7*prev + (raw*5000/4095*TARGET_VOLTAGE_DIVIDER)/100) >> 3`

  `TARGET_VOLTAGE_DIVIDER = 80` 由网表分压比推出：`(33k+4.7k)/4.7k = 8.0213`，
  AM32 该表达式单位为 10 mV，故 `10*8.0213 ≈ 80`（-0.26%）。ADC 参考为 5V，
  取决于板上 U3(SCT2600TVBR) 精度，**未标定**。
- 电流（单位 10 mA）：
  `actual_current = (raw*5000/41 - CURRENT_OFFSET*100) / MILLIVOLT_PER_AMP`

  `MILLIVOLT_PER_AMP = 50`：INA180A2（增益 50）× 1 mΩ 采样电阻 R4（低侧）。
  `CURRENT_OFFSET = 0`（未实测零点）。
- **该电流通道当前不运行，也不是保护**：Direct App 默认关闭 ADC DMA。即使后续恢复，
  DMA 采样与 PWM 周期不同步，且增益/零点未标定；任何过流保护声明都不成立（B4）。

---

## 4. 构建与烧录

### 4.1 构建（Keil C251）

```
Keil uVision5 → 打开 firmware/DirectApp/AI8051U_DirectApp.uvproj
Target: DirectApp   （器件 STC8051U-32Bit Series，MCS-251）
```

Windows 上可直接用 GUI；Linux 下用 Wine 前缀（见 §4.1.1）。

工程关键设置（相对参考工程 `ref/.../AM32_AI8051U.uvproj` 的改动）：

| 项 | 参考工程 | 本工程 |
|---|---|---|
| C251 MiscControls | `INTVECTOR(0x1000)` | **空** |
| Lx51 ReserveString | `0xFF0003-0xFF1003` | **`0xFFF800-0xFFFFFF`** |
| `CLOCK(...)` | 35 MHz | **40 MHz**（与 `CPU_FREQUENCY_MHZ` 一致） |
| IncludePath | `.\Inc;.\Mcu\8051u\Inc` | `..\Inc;..\Mcu\8051u\Inc` |
| 新增源文件 | — | `..\Src\direct_app.c` |
| CPU 内存 | `IROM(0xFF0000-0xFFFFFF)` | 不变（reset 向量位于 `0xFF0000`） |
| Output → HEX format | HEX-80 | **HEX-386**（`<HexSelection>1</HexSelection>`） |

> `CLOCK(...)` 只告诉 Keil 库/链接器按 40 MHz 生成延时和除法；真正的系统时钟由
> `configSystemClock()` 从内部 IRC 建立（`CHIPID18/24` 校准），见 B2。

构建后必须检查 `.map`（见 §6.3 与 §8）：

1. `RESET`/`?C_STARTUP` 位于 `0xFF0000`，向量表在 `0xFF0000` 起（**无** `0x1000` 偏移）；
2. 代码段不与 `0xFFF800-0xFFFFFF`（EEPROM 保留区）重叠，链接器不应有覆盖警告；
3. `adc_dma_buffer` / `dma_buffer` / `aTxBuffer`（`xdata`）地址必须位于
   `0x10000` 以下 — DMA 地址寄存器 `DMA_ADC_RXA*`、`DMA_UR1R_RXA*`、
   `DMA_UR1T_TXA*` 只有 16 位，而本工程 `.uvproj` 声明的 XRAM 地址空间为
   `0x10000-0x17FFF`，因此存在潜在地址映射冲突。
   **不能仅凭“buffer < 0x10000”作为已满足条件**：必须由 Keil C251 的 `.map`、
   C251 pointer/link map 与 STC DMA 手册共同确认地址模型和指针 ABI 后，才能恢复。

   现状（2026-12）：`.map` 显示 `EDATA 0000H-07FFH`、`XDATA 010000H` 起，
   `aTxBuffer`/`adc_dma_buffer`/`dma_buffer` 都在 XDATA（≥0x10000），
   而 `DMA_UR1T_TXA*`、`DMA_UR1R_RXA*`、`DMA_ADC_RXA*` 只有 16 位，
   所以这几条路径**仍然关闭**，Direct App 默认不启动 ADC RX、UART RX DMA，
   也不启动 KISS 遥测的 TX DMA。

   例外：ESC Bus 的 TEL 用 **UR1T_DMA** 发送，缓冲 `escbusTx` 显式声明成
   `xdata`，落在 `0x0101CB`（01 段内，偏移 `0x01CB`）。DMA 读的是内部扩展
   数据区 `01:0000-01:FFFF`，`TXA*` 装的是段内偏移，所以 xdata 才是对的位置；
   放进 edata 时 DMA 会去读 `01:xxxx` 的未使用空间（实测：发满 22 字节、内容
   全错、对端 CRC 错为 0）。`verify_direct_app.py` 的 E-07 在每个含 DMA 发送
   代码的归档镜像 `.map` 上复核缓冲是否在 01 段。帧长 22 字节、484 µs，
   这一条把“TEL 塞不进 1 ms 超帧”彻底解决（协议文档 §9.2）。
4. **中断向量数量与来源**（对应 `tools/verify_direct_app.py` 的 `B1`/`AC-10` 检查）：
   B1 已关闭，所以默认构建允许 `?PR?IV?1`(TMR0)、`?PR?IV?20`(TMR4) 与
   `?PR?IV?21`（比较器，位于 `FF00ABH`，必须伴随 `?PR?CMP_ISR?_?STC8051U_IT`）；
   **任何构建都不得出现 `?PR?IV?41`**——P4.1 口中断在 C251 中不可编码，
   它的来源（`P4INTE`/`P4IM0`）在 Direct App 里必须始终屏蔽。

### 4.1.1 实际构建记录（Keil C251，已执行）

构建环境：Wine 前缀 `~/.local/share/c251-wine` 内的 Keil `UV4.exe` + `C251 V5.60`。
本机可直接编译，无需 Windows。

```fish
# fish 写法：先设变量，再执行
set UV4 /home/Sighthesia/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe
WINEPREFIX=/home/Sighthesia/.local/share/c251-wine wine "$UV4" \
    -r AI8051U_DirectApp.uvproj -t DirectApp -j0 -o /tmp/opencode/build_direct.log
```

```bash
# bash 写法
UV4=/home/Sighthesia/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe
WINEPREFIX=/home/Sighthesia/.local/share/c251-wine wine "$UV4" \
    -r AI8051U_DirectApp.uvproj -t DirectApp -j0 -o /tmp/opencode/build_direct.log
```

编译后**只看两行**确认结果（`fixme:` 开头的 Wine 输出是噪声）：

```
Program Size: data=... code=...
".\Objects\AI8051U_DirectApp" - 0 Error(s), 118 Warning(s).
```

结果（2026-11-03 实测）：`0 Error(s), 118 Warning(s)`，
`data=26.7 edata+hdata=858 xdata=412 const=2522 code=14183`。
告警绝大多数为 `register` 关键字被 C251 忽略与未调用段的 `L16/L57` 提示，产物：

| 产物 | 位置 |
|---|---|
| 目标文件 | `firmware/DirectApp/Objects/AI8051U_DirectApp` |
| HEX（HEX-386） | `firmware/DirectApp/Objects/AI8051U_DirectApp.hex` |
| MAP | `firmware/DirectApp/Listings/AI8051U_DirectApp.map` |

map 实测（默认构建 = B1 已关闭，`Program Size: data=26.7 edata+hdata=857 xdata=412 const=2522 code=14106`）：

| 检查 | 实测值 | 结论 |
|---|---|---|
| 复位向量 | `FF0000: 02 27 10` → `LJMP 0xFF2710` | 命中 `?C_C51STARTUP`，从 0 地址直接启动 |
| 中断向量 | `?PR?IV?1`(TMR0)、`?PR?IV?20`(TMR4)、`?PR?IV?21`(CMP，`FF00ABH`) | B1 已关闭；**无 `?PR?IV?41`**（见 §4.1.2） |
| CODE 段 | `FF0000-FF3719` | 与参考工程不同，**不再**从 `0xFF1003` 起 |
| HCONST 段 | `FF371A-FF40F3` | 镜像末尾 `0xFF40F3` |
| EEPROM 保留 | `RESERVE (0xFFF800-0xFFFFFF)` | 代码/常量未侵入 |
| `adc_dma_buffer` | `0x010000` | **高于 16 位可寻址**，见下 |
| `dma_buffer` | `0x010108` | 同上 |
| `aTxBuffer` | `0x010188` | 同上 |

结论：**DMA 地址阻塞已被 map 证实而非排除**。`adc_dma_buffer` 位于 `0x010000`，
截断到 16 位得到 `0x0000`，`DMA_ADC_RXAH/RXAL` 会把 ADC 结果写到低地址区。
因此 Direct App 继续保持 ADC/UART DMA 关闭，本项仍是未关闭阻塞。

中断表只含 C251 能编码的向量（0–31）。`P4INT`(41)、`DMA_UR1T`(50)、`DMA_UR1R`(51)
的向量超出 C251 `INTERRUPT(n)` 范围：`stc8051u_it.c` 只保留 TMR0/TMR4 等可编码中断，
并在 Direct App 里把 UART1 DMA 等来源整体屏蔽。比较器过零不再走 P4.1 口中断，
而是走**比较器自身的中断**（向量 21，`00ABH`，C251 可编码），见 §4.1.2；
**任何构建都不得出现 `?PR?IV?41`**，`tools/verify_direct_app.py` 的 `B1` 检查会拒绝它。

HEX 格式也在此次构建中被修正：C251 的 `OH251` 需要 `HexSelection=1` 才输出
HEX-386。此前输出以 `:10000000...` 开头（无扩展基址记录），烧录会被写到 `0x0000`。
正确文件以 `:0200000400FFFB` 开头，与 `AI8051U_ESC_V2.0.5.hex` 一致。
`tools/verify_direct_app.py` 的 `AC-10` 检查已覆盖这两点（复位向量与 HEX-386 基址）。

### 4.1.2 过零中断：为什么不用 P4.1 口中断（向量 41），而用比较器中断（向量 21）

参考移植（`ref/Icey7122_AM32_AI8051U`）把比较器结果用 `CMPOE=1` 输出到 **P4.1**，
再用 **P4.1 口中断**（`P4INT`，向量 41，向量地址 `014BH`）作为过零中断入口
（`commutate.h` 里 `P4INTE |= 0x02`，`P4IM0` 选边沿）。

**这条路在 Keil C251 里不可用**：`INTERRUPT(n)` 只接受 `0..31`。用本地 Wine 前缀里的
原版 C251 V5.60 实测（3 行测试文件）：

```
*** ERROR C168 IN LINE 2: interrupt: value not in range 0 ... 31
```

所以 Direct App 采用**方案 A：比较器自身的中断，向量 21（向量地址 `00ABH`）**；
`STC8051U.H` 已提供 `CMP_VECTOR 21`。好处：不需要汇编向量桥、不需要给 Keil 打补丁、
`CMPOE` 可以保持 0，**P4.1 继续作状态灯（LED1）**。

映射表（AM32 概念 → STC 寄存器/位）：

| AM32 概念 | 参考移植（P4.1 口中断） | Direct App 方案 A（比较器中断） |
|---|---|---|
| 过零中断入口 | `P4INT`（向量 41，`014BH`） | 比较器中断（向量 21，`00ABH`，宏 `CMP_VECTOR`） |
| 中断使能/屏蔽 | `P4INTE` bit1 | `CMPCR1.PIE`（上升沿）/ `NIE`（下降沿）；`maskPhaseInterrupts()` 把两者清 0 |
| 边沿选择 | `P4IM0` bit1（1=上升沿） | 同样是 PIE/NIE；`changeCompInput()` 只把边沿记入 `comp_edge_rising`，真正的使能在 `PeriodElapsedCallback()` → `enableCompInterrupts()` |
| 中断标志 | `P4INTF`（软件写 0） | `CMPCR1.CMPIF`（软件写 0，手册 13.5.19；ISR 里 `interruptRoutine()` 之后清零） |
| 读比较器电平 | `CMPRES` | `CMPRES`（不变，`getCompOutputLevel()`） |
| 比较器输出到 P4.1 | `CMPOE=1` | `CMPOE=0`（P4.1 归状态灯） |
| CMP+ 选相 | `CMPEXCFG`（`phaseouts.c` 每步写） | 不变 |
| CMP- | 固定 P4.4（与 P4.5 同脚 = 虚拟中性点） | 不变 |
| 迟滞/滤波 | `CMPCR2=41`（LCDTY）、`DISFLT=0`、`CMPO_S=1` | 不变（延迟未标定，见 §6 B1、§9） |

为什么边沿要单独记一个变量：`P4IM0` 只管边沿、`P4INTE` 只管使能，而比较器的
`PIE`/`NIE` **同时**是边沿选择和中断使能。“在 `changeCompInput()` 里直接写 PIE/NIE”
会让低速轮询模式（`old_routine`，`zcfoundroutine()`）在换相时提前打开中断；因此
`changeCompInput()` 只写 `comp_edge_rising`，成对的 `CMPIF=0` + `PIE/NIE` 只出现在
`enableCompInterrupts()`（即 `PeriodElapsedCallback()`/`startMotor()` 的既有位置），
语义与参考实现一致。

`CMPIF` 的**清零时机**同样需要留意，且同样**未验证**：ISR 里是
`interruptRoutine();` 之后才写 `CMPIF = 0`（与手册 13.5.19 的 `CMP_Isr` 示例一致），
而 `enableCompInterrupts()` 在挂新边沿之前会再清一次。“ISR 执行期间又发生一次边沿”
会不会丢一个过零，取决于硬件对 `CMPIF` 的置位/写 0 行为——列入 §9 第 7 条标定。

代码位置：`../Mcu/8051u/Inc/commutate.h`（宏分支）、`../Mcu/8051u/Src/commutate.c`
（`comp_edge_rising`）、`../Mcu/8051u/Src/stc8051u_it.c`（`CMP_IRQHandler`）、
`../Src/direct_app.c`（`directAppEnableComparatorZeroCross()`）、`../Src/main.c`
（调用点）。**整条新路径都挂在 `DIRECT_APP_B1_COMPARATOR_CLOSED` 之下**；
该宏已于 2026-10-19 上机判定后置 1，但运行期仍受 B2..B5 闸门约束。

**构建实录**（本机 Keil C251 V5.60 / Wine，2026-10-19，四个补丁应用之后）：

| 构建 | Define | 结果 | map 中的中断向量 |
|---|---|---|---|
| 默认（B1 已关闭） | 空（`<Define></Define>`） | `0 Error(s), 112 Warning(s)`，`data=26.7 edata+hdata=857 xdata=412 const=2522 code=14106` | `FF00ABH ?PR?IV?21`、`?PR?CMP_ISR?_?STC8051U_IT @FF3176H`；**无 41**（另有 `?PR?IV?1`/`?PR?IV?20`） |
| 补丁前对照 | 空（B1 仍为 0） | `0 Error(s)`，`data=18.7 edata+hdata=856 xdata=412 const=2517 code=14106` | 仅 `?PR?IV?1`、`?PR?IV?20`；**无 21、无 41** |

（两行的 `code` 恰好同为 14106，但镜像并不相同：B1 关闭后 `?PR?IV?21` 与 `CMP_ISR`
进了镜像，`data` 18.7→26.7、`const` 2517→2522。判断是否生效要看向量表与符号，
不要看 `code` 总数。）

> 注意：这些是**编译/链接事实**，只证明向量 21 的 ISR 能装进镜像、向量 41 没有出现。
> 它**不**证明过零检测能用——过零的时序、滤波延迟与 AM32 算法的配合全部未上机，见 §9。

### 4.1.3 中断优先级与定时器时间基（**B1 判定后已应用，运行行为待上机验证**）

本节的分析来自**代码与手册证据的推导**；(a)(b) 是当时的现状与依据，(c)(d)(e) 的修复已经
写进代码（2026-10-19，与 B1 判定一起）。**没有任何一项做过电机运行验证**：B3..B5 未关闭，
`directAppSafeIdleLoop()` 仍然吃掉整个运行期，所以这几处改动目前只是"编译进去、上电不执行"，
第一次带电机验证时按 `VALIDATION_CHECKLIST.md` D 节逐项确认。

#### (a) 参考实现原本的排布：3 / 2 / 0

| 中断 | 级别 | 证据 |
|---|---|---|
| 换相定时器 TMR0（COM） | **3（最高）** | 参考实现用 `PT0H = 1; PT0 = 1;`（`../Mcu/8051u/Src/peripherals.c` 的 `TMR0_Init()`；原代码只在非 Direct App 分支里写，现改为无条件写） |
| 零交叉（参考走 P4.1 口中断，向量 41） | **2** | 参考实现 `peripherals.c` 的 `PINIPH = 0x10` ⇒ `P4IPH = 1`、`P4IP = 0`（手册 14.1.4：`PINIPL/PINIPH` 是端口中断优先级寄存器，`0/1/2/3`）；改用向量 21 后对应位是 `PCMPH/PCMP` |
| 20 kHz 主环 TMR4 | **固定最低（无优先级位）** | 手册 13.1 中断源表把 Timer4 列为「优先级固定为最低优先级」；13.3 表中 Timer4 行没有优先级设置位，`STC8051U.H` 里也不存在 `PT4/PT4H` |
| 上游 AM32 同构 | — | `ref/AM32/Mcu/e230/Src/peripherals.c:69` 比较器 `nvic_irq_enable(ADC_CMP_IRQn, 0)`（最高）、同文件 `:215` 20 kHz 环 `TIMER13_IRQn` 级别 3（最低）；`ref/AM32/Src/main.c:2094-2101` 把 `COM_TIMER_IRQ` 与 `COMP0/COMP1_IRQ` 一起放在最高级 |

#### (b) 当时的现状：全部级别 0（漏设）——**已修**

- `PT0H/PT0` 只在 `#else`（非 Direct App）分支里写 ⇒ Direct App 里换相 TMR0 也是级别 0。
- 过零改用**比较器中断（向量 21）**后，对应的优先级位不再是 `P4IP*`，而是
  `PCMP/PCMPH`（`STC8051U.H:230/240`，手册 13.3 表中 CMP 行「`PCMP,PCMPH` 0/1/2/3」），
  而**没有任何代码写它** ⇒ 零交叉级别 0。即：`PINIPH = 0x10` 这条"零交叉＝级别 2"的
  设定在换到向量 21 之后失效了，这是需要补回来的点。
- 后果：零交叉与 20 kHz 主环**同级**。手册 13.2 原文「当两个相同优先级的中断同时产生时，
  将由查询次序来决定系统先响应哪个中断」，13.3 表的次序是 TMR0(1) → TMR4(20) → **CMP(21)
  最后** ⇒ 主环先被服务、零交叉排在后面；TMR4 无法被调低（本来就最低），只能把零交叉调高。
- **不会丢沿**：手册 19.3.1 原文「当 PIE 或 NIE 被使能后，若产生相应的中断信号，硬件自动将
  CMPIF 置 1，并向 CPU 提出中断请求。此标志位必须用户软件清零」⇒ 被同级拖住只是**延迟**，
  不是丢失。真正会丢沿的只有 AM32 自己主动消隐 `maskPhaseInterrupts()`（`PIE/NIE = 0`）的窗口。

#### (c) 修复（已应用）

1. `TMR0_Init()` 现在无条件写 `PT0H = 1; PT0 = 1;`（换相级别 3）；`ET0` 仍保持 0，
   Direct App 不会因为这条改动而开始换相。
2. `directAppEnableComparatorZeroCross()` 加了 `PCMPH = 1; PCMP = 0;`（零交叉级别 2，
   复刻参考实现的 3/2/0）。该函数只在运行时闸门放行后才会被调用。
3. 代价与风险（**未上机验证**）：多一级嵌套；EDATA 栈只有 256 B（map `?STACK`
   0x26B-0x36A），`CMP_ISR` 用 `USING(2)`、TMR0 用 `USING(1)`、TMR4 用默认 bank 0，
   寄存器组不冲突，但**必须上机确认嵌套后不溢栈**，且 TMR4 的实际执行时间会被进一步拉长
   （见 (f)）。

#### (d) TMR1 时间基（已改为 1 µs/tick）

- 旧：`TMR1_Init()` 的 `TM1PS = CPU_FREQUENCY_MHZ / 2 - 1` ⇒ 2 MHz ⇒ **0.5 µs / tick**。
  上游 AM32 的 interval 计数约定是 **µs**（`ref/AM32/Src/functions.c:52` 注释
  "as 16bit microseconds"，`ref/AM32/Src/main.c:2230` "ecom time is time for one electrical
  revolution in microseconds"）。
- 影响：换相角运算本身**自洽**（`commutation_interval`/`waitTime`/`advance` 在同一 tick 下按
  比例运算），但**所有把它当 µs 用的硬编码阈值等效减半**：`INTERVAL_TIMER_COUNT() < 125`、
  `average_interval > 125`、`average_interval > 2500`（轮询↔中断切换点）、
  `commutation_interval > 2500 / 2000 / 500`、`bad_count_threshold = CPU_FREQUENCY_MHZ / 24`。
- 决定：把时间基改成 1 µs（`TM1PS = CPU_FREQUENCY_MHZ - 1`），**并且 TMR0 同步改成
  `TM0PS = CPU_FREQUENCY_MHZ - 1`**。两个必须一起改：`waitTime` 用 TMR1 tick 计量、再装进
  TMR0，tick 不一致会把换相等待变成一半。这样所有上游 µs 常量回到原意。
- 代价：16 位计数器在 1 µs 下的量程从 32.7 ms 变为 65.5 ms（更宽），`INTERVAL_TIMER_COUNT()
  > 45000` 的含义也随之从 22.5 ms 变成 45 ms。**低速端仍有 65.5 ms 溢出上限**，第一次带电机
  时要用已知转速核对一次换相间隔（转速 × 极对数），确认没有溢出。
- 这一项**不能算已验证**：只有电机真正转起来、且用已知转速核对过间隔计数，才能关闭。

#### (e) PWM 工作时钟：手册自相矛盾，现在由代码显式设定

- 时钟路径：`PWMA 工作时钟 = HSCLK / PWMA_CLKDIV`，`HSCLK = HSIOCK / HSCLKDIV`
  （手册 6.3.11 / 6.3.13 与时钟树），`CLKSEL = 0x00` 时 `HSIOCK = MCLK`，
  且 `peripherals.c` 已写 `HSCLKDIV = 0x00` ⇒ HSCLK = 40 MHz。
- `PWMA_CLKDIV` 的**复位值手册有两处互相矛盾**：SFR 复位值表写 `0000,0010`（= 2 ⇒ HSCLK/2
  ⇒ 20 MHz ⇒ 本工程 `PWM_AUTORELOAD` = 1665 得 **12 kHz**），而 XFR 寄存器复位值总表写
  `0000,0000`（⇒ 40 MHz ⇒ 24 kHz）。三份参考实现（本工程、`ref/Icey7122...`、
  `ref/Seekfree...`）**都不写这个寄存器**。
- 已做：`PWMA_Init()` 里显式写 `PWMA_CLKDIV = 0x00;`（手册 6.3.13：0 和 1 都是 `/1`），
  让 `PWM_CLOCK_MHZ = CPU_FREQUENCY_MHZ` 由代码保证而不依赖复位值。
- 仍需上机：示波器测相端周期（24 kHz ⇒ 41.67 µs，若量到 83.3 µs 则说明实际分频不是 /1）。
  归入 B2。

#### (f) 20 kHz 主环耗时（仅量级估算，必须实测）

- 251「一个周期数等于一个系统时钟」（手册 A.1.2），`CKCON/WTST = 0`
  （`peripherals.c:60-61`）⇒ 25 ns/周期、无代码等待。
- map 规模：`tenKhzRoutine` 914 B、`doPidCalculations` 303 B（乘除由 TFPU/MDU32 硬件加速），
  按 ≈2 B/指令估算 ⇒ 常路径约 300-600 周期 ≈ **8-15 µs**；每 20 拍（`PID_LOOP_DIVIDER` ⇒
  1 kHz）的 PID 那一拍可能到 **30-50 µs**（±2× 不确定度）。
- 若实测 ≥ 50 µs（20 kHz 周期）：`T4IF` 在进入中断时已由硬件清零，超时会让主环连续重入、
  近乎吃满 CPU，同级且查询次序最后的 TMR0/CMP 只能抢到缝隙 ⇒ 换相抖动/失步。**必须用空闲
  GPIO 翻转实测**（见 `VALIDATION_CHECKLIST.md` D 节）。

#### 4.1.4 用示波器量 `CMPCR2` 延迟：`DIRECT_APP_CMPO_ON_P41`

`CMPCR2 = 41` 的 LCDTY 数字滤波在每个边沿上引入固定延迟，直接等价于相位误差，
至今**未标定**。要量它，示波器必须能看见**比较器输出本身**的翻转时刻，而不是 BEMF。

问题在于 P4.1（LED1）被心跳占用。`CMPO_S` 和 `CMPOE` 容易混淆：

| 位 | 地址 | 作用 |
|---|---|---|
| `CMPO_S` | `P_SW2^3` | 选择比较器输出**走哪个引脚** |
| `CMPOE` | `CMPCR1^1` | 是否**驱动**该引脚 |

**只改 `CMPO_S` 不会有任何可观测变化**，必须同时置 `CMPOE = 1`。这是实测踩过的坑。

诊断变体 `rx_cmpo` 打开 `DIRECT_APP_CMPO_ON_P41=1`，把 P4.1 交给比较器：

```fish
python3 tools/flash/stcgal_flash.py --image rx_cmpo --run
```

代价：**LED1 熄灭是预期的**，不是故障。看门狗与安全输出不受影响；向量 41 仍然屏蔽，
所以使能引脚不会连带使能口中断。该宏要求 `DIRECT_APP_BENCH_DIAG=1`，否则编译期报错。

测量方法：

1. C1 探一相 BEMF（`P4.6`/`P5.0`/`P5.1`），C4 探 P4.1 的比较器输出
2. 触发在 C4 翻转，看 C1 上真实过零点与 C4 边沿的时间差
3. 该差值即 `CMPCR2=41` 的总延迟；改成 0/11/21 再测，得到一组标定值

### 4.2 烧录设置（必须与固件一致）

**用 `tools/flash/stcgal_flash.py`，不要用 STC-ISP**。完整接线、参数与原因见
`docs/FLASHING.md`。下表只记与固件一致性的要求：

| 选项 | 要求 | 原因 |
|---|---|---|
| IRC 频率 | 任意（脚本固定告诉 BSL `-t 24000`） | `configSystemClock()` 在复位后用 `CHIPID18/CHIPID24` 自行把 HIRC 校准到 40 MHz，不依赖 ISP 写入的 `IRTRIM`。ISP 值只影响复位到 `configSystemClock()` 执行前的极短窗口（B2） |
| 选项字节 / 数据闪存区 | **不写**（`--skip-options`） | 写选项字节已实测会让芯片不再启动（`docs/FLASHING.md` §5）。出厂 `program_eeprom_split=65024` 下 `0xFFF800` 在程序区，`saveEEpromSettings()` 的 IAP 擦除会被拒，台架镜像会静默退回安全待机 |
| 上电启动看门狗 | 任意 | `directAppSafeIdleLoop()` 每轮喂狗 |
| 外部晶振 | 不使用 | 固件从不使能 XOSC（详见 B2） |

> 注意：`AI8051U_32_MDU32.LIB` / `AI8051U_32_TFPU.LIB` 来自 Keil C251 安装目录；
> `STC8051U.H` 已随仓库提供（`../Mcu/8051u/Inc/STC8051U.H`），来源为
> SeekFree/STCAI8051U_Library 的 `stc8051u_32bit.h`（GPL-3.0，保留原许可声明）。

---

## 5. 安全闸门与关键行为

### 5.1 启动顺序（`../Src/main.c`）

```
initAfterReset()              // CKCON/WTST/EAXFR(访问 XFR)/IAP_TPS；无 RSTFLAG 握手
directAppInit()               // 最早的安全 GPIO：ENABLE=0、6 个栅极输入=推挽低、nFAULT/P3.7 高阻、P1.6/P1.7 高阻、状态灯输出
initCorePeripherals()         // 时钟、GPIO、CMP(输出禁用、PIE/NIE 清零)、UART1、PWMA(ENO=0/MOE=0)、
                              // TMR0/1/3/4/11、UN_PWMB；Direct App 跳过 UN_UART_Init/ADC_Init/
                              // telem_UART_Init；GPIO_Init 后 directAppReassertSafePins 确保
                              // P1.6/P1.7/P3.7 浮空
loadEEpromSettings()          // 读 512B 数据闪存；空白(0xFF)则用默认值
[版本不符→仅 RAM 默认，不自动写 flash]
armed/inputSet/... = 0       // 空白/非法 EEPROM 强制 disarmed
#if !DIRECT_APP_B3_INPUT_CLOSED // B3 编译期闸门
directAppSafeOutputs(); directAppSafeIdleLoop();
#endif
if (!directAppMotorEnablePermitted()) { directAppSafeOutputs(); directAppSafeIdleLoop(); }
[B1 closed 构建] directAppEnableComparatorZeroCross();  // CMPEN=1，CMPOE=0，PIE/NIE 仍为 0
ET0 = 1; IE2 |= 0x40;        // 到此才开始跑 AM32 主环
... 正常 AM32 路径（仅当闸门放行）...
```

> `directAppEnableComparatorZeroCross()` 只在 `DIRECT_APP_B1_COMPARATOR_CLOSED=1` 且
> 运行期闸门整体放行时才被编译/执行；它只打开比较器，不打开比较器中断（边沿由
> `PeriodElapsedCallback()` 每步挂）。见 §4.1.2。

### 5.2 为什么栅极输入用“推挽拉低”而不是 `allOff()`

STC PWMA 在通道关闭（`CCiE=0`，即 `allOff()` 的 `CCER=0`）时会把引脚交回 GPIO；
`GPIO_Init()` 只做了速度/驱动强度设置，模式仍为复位默认的准双向口，带弱上拉 ⇒
两个栅极输入都会呈现逻辑高。DRV8320H 有防直通，但那是“高侧+低侧输入同时为高”
的未定义驱动状态。本目标改为：`ENO=0` + `MOE=0`（`BKR=0x00`，输出强制为
`OISR` 空闲电平）+ `OISR=0x00` + 引脚为推挽输出低 ⇒ 不依赖 PWM 外设状态，
栅极恒为低。

### 5.2.1 `directAppSafeOutputs()` 的写入顺序是安全前提，不能重排

PWM 模式 1 下 `OCiREF` 是 `CNT < CCR`。若在通道**仍使能**时清 `CR1.CEN`，
而 `CNT` 恰好小于 `CCR`，则 `OCiREF` 永久为真、相输出**锁死为静态高电平**，
半桥高侧硬导通，同时低侧仍在被脉冲 —— 直通。

姊妹工程 DirectAPP 实测到过这个现象：A 相高侧输入（P0.0）保持 100% 高电平
45.4 ms 无任何边沿，同桥臂低侧栅极每 4.020 ms 被脉冲 12 µs，DRV8320H 拉低
nFAULT（`docs/DIRECTAPP_ADAPTER_ARCHITECTURE.md` §6）。

因此顺序固定为：**先 `ENO=0` 与 `CCER1/CCER2=0`（所有通道关闭），再清 `CR1.CEN`**，
然后才 `BKR=0`（MOE）与 `OISR=0`。

这条顺序由 `tools/verify_direct_app.py` 的三条检查守护：

| 检查 | 内容 |
|---|---|
| `channels are disabled before the counter is stopped` | `CCER1` 在函数体中出现的位置早于 `CR1` |
| `MOE is cleared after the counter stops` | `BKR` 晚于 `CR1` |
| `CEN is only cleared inside directAppSafeOutputs` | 全工程只有一个清 `CEN` 的位置 |

第三条同样重要：第二个清除点不会被前两条覆盖。当前 `peripherals.c` 的
`PWMA_Init()` 用的是整字写 `PWMA->CR1 = 0x00`（初始化阶段，通道本来就关），
不是 `&= ~0x01`，所以不构成第二个清除点。

### 5.3 P3.7 未使用

网表中 U1/U5 的 pin 14 (P3.7) 没有连接；pin 17 是电源 GND 脚，不能推导 P3.7 接地。
`EXIT3_Init()` 原来把它配成推挽输出并置 1，现已改为高阻输入；INT3 只作软件触发用
（`IC_IRQHandler` / `IC_UART_IRQHandler` 写 `INT3IF`），手册 13.5.6 明确 INT3 仅下降沿触发，
静态引脚不会产生外部中断。

### 5.4 EEPROM / IAP

- 保留区：`0xFFF800` 起 512 B（`EEPROM_START_ADD` / `EEPROM_RESERVED_SIZE` /
  `EEPROM_END_ADD`），链接器保留整段 `0xFFF800-0xFFFFFF`。
- `save_flash_nolib()` 增加范围校验，只允许写保留区；`saveEEpromSettings()`
  校验结构体大小与地址。
- `CMD_FAIL` 是“需软件清零的失败标志”，原 `while (CMD_FAIL);` 在命令被拒
  （例如地址不在 EEPROM 区）时会**死循环**，上电即挂死。现改为带上限等待
  （`iap_wait_command()`），失败即退出并安全返回，不写坏代码区。
- 空白 EEPROM（0xFF）时 `loadEEpromSettings()` 使用默认值：`input_type=0xFF`
  ⇒ 无输入类型 ⇒ 即使闸门放开也无法进入运行（这是有意的第二道默认安全）。

### 5.5 如何（以及不能）放开闸门

`../Inc/direct_app.h`：

```c
#define DIRECT_APP_MOTOR_ENABLE_ACK 0     /* 总开关 */
#define DIRECT_APP_B1_COMPARATOR_CLOSED 1 /* 已上机判定（2026-10-19） */
#define DIRECT_APP_B2_CLOCK_CLOSED 0      /* B2..B5 仍必须逐个为 1 */
...
```

或在 Keil 工程 `C251 → Define` 里定义同名宏（默认留空即可）。
**每个 Bx 只允许在“该阻塞项已解决并上机实测通过”后置 1。**
全部满足后才会走正常 AM32 路径。注意即使放开 B1，无感换相也还需要过零标定（§9 第 7 项），
且 B2..B5 未关闭时这条路根本执行不到。

> B1 已置 1，所以 `../Src/direct_app.c` 的 `directAppEnableComparatorZeroCross()` 与
> 向量 21 的 ISR 已编进默认镜像（§4.1.2、§6 B1）。这仍然只是"代码就位"——过零时序、
> 滤波延迟与提前角的配合必须先在台上标定，标定前不得把它当成无感换相可用。

### 5.6 心跳灯（P4.1）为什么改用 TMR3 时基

首个上机样品（`0 Error(s)` 的本次构建）观察到：P4.1 上的 LED1 **高频闪烁、肉眼接近常亮**，
而不是 §1 原先写的“0.3–0.5 s 翻转一次”。原因不是故障，而是节拍实现方式错了：

- 原实现用 `DIRECT_APP_LED_TOGGLE_COUNTS = 3000` 数循环趟数。安全待机每一趟只有
  `directAppSafeOutputs()` + 喂狗 + 计数器，在 40 MHz 下只有几微秒量级，
  3000 趟远小于 0.3 s ⇒ 实际翻转在几十 kHz 量级 ⇒ 看着像常亮。
  该“0.3–0.5 s”是文档按错误的每趟耗时估计写出来的，**从未实测**。
- 现实现改为在 `DIRECT_APP_LED_BLINK_MS`（默认 250 ms）内用
  `delayMicros(DIRECT_APP_WDT_FEED_MS * 1000)`（TMR3，预分频按 `CPU_FREQUENCY_MHZ`
  配置）分步等待，每步都喂狗并重申安全态，等待结束翻转 LED。
  于是 LED 为 **2 Hz 方波（周期 500 ms）**，与编译后的循环耗时无关。
  每步 10 ms 喂狗是必须的：`IWDG_Init()` 用 `WDT_PS=4`，按手册 8.1.1 公式
  `12 × 32768 × 2^5 / SYSclk ≈ 315 ms @40 MHz`，即看门狗预算只有约 0.3 s
  （该预算本身也随主频变化），所以长等待期间必须持续喂狗。

**这一现象已被用作 B2 的粗观测手段**：等待时间由“按 40 MHz 配置的 TMR3”产生，所以

```
实测翻转周期 ≈ 500 ms × (40 MHz / 实际主频)
```

用秒表量 10 个周期（应为 5.0 s）：若明显偏长/偏短（例如 8 s 或 3 s），说明实际主频不是
40 MHz，或 TMR3 预分频/时钟源与 `CPU_FREQUENCY_MHZ` 不符。它只能做**粗判**
（秒表分辨率有限），不能替代 B2 要求的 P4.7 时钟输出/DShot 级示波器测量。

> **2026-10-19 示波器实测**（默认构建，`bench/2026-10-19-scope-safeidle/`）：50 s 原始采样
> 里 100 个完整周期，均值 **499.636 ms**、σ=62.8 µs、2.00146 Hz、占空比 50.000 %。
> 与 500 ms 差 **−0.073 %** ⇒ `CPU_FREQUENCY_MHZ=40` 下 TMR3 的 1 µs/tick 与标称一致。
> 注意这只是"定时器节拍正确"的证据：TMR3 走 SYSclk/分频路径，而 **HSCLK（PWMA 时钟源）
> 是另一条分支**，两者都由 `configSystemClock()` 设置但可以独立出错，所以 B2 仍未关闭。

> **2026-10-20 复测**（同一镜像、未重烧，`bench/2026-10-20-scope-heartbeat-and-rails/`）：
> 50 s 帧 99 个周期，均值 **499.849 ms**（**+0.030 %**）、σ=48.6 µs、占空比 **50.0001 %**；
> 周期全部落在 499.748–499.980 ms，**没有 250/750 ms 级的异常间隔 ⇒ 这 50 s 内没有复位**。

> 顺带结论：LED 在闪 ⇒ 复位后确实执行到了 `configSystemClock()` 之后的安全待机循环，
> 直启、GPIO、TMR3 都在工作；但它**不能**单独证明主频就是 40 MHz（B2 仍为打开状态）。

---

## 6. 阻塞项（未解决前不允许电机使能）

### B1 — 无感过零（比较器负端接虚拟中性点）：**已通过上机判定（2026-10-19）**

**前一版结论**是“本封装没有 P4.4，比较器负端只能用内部 1.19 V，无感换相不可能”。
新证据表明该结论**站不住**，但手册自相矛盾，必须由一次板上实验定案。

证据（按强度）：

1. **引脚表**：手册 2.1.3（LQFP48/QFN48 管脚图）的引脚功能串把 P4.4 与 P4.5、CMP-
   列在**同一引脚**上：
   `P4.5/ALE/CMPO/QSPIIO3_3/P4.4/RD/TxD_4/CCP2_2/PWMAPS5_2/CMP-`；
   PDIP40 表（2.1.2 附近）同样把该功能串放在 pin 30。也就是说 48 脚封装的 P4.4/P4.5
   是同一个 pad，`CMP-` 随 P4.5 一起引出。
2. **手册 19.0 的文字**却写“LQFP48 和 LQFP44 都没有 P4.4 口，所以比较器的负端只能
   选择内部 1.19V 的参考”——与上一条直接冲突。
3. **量产参考设计**：`ref/AI8051U_BLDC_Project`（SeekFree AI8051U34K 无感电调，含说明书
   与测试视频）的原理图逐脚与本板一致：**pin 30 = MID（虚拟中性点）、pin 31 = CMPO、
   pin 32 = ABMF、pin 25 = CBMF**；其 `bldc/comparator.c` 正是用
   `CMPEXCFG = 0x00/0x01/0x02`（`CMPNS=0` ⇒ 负端 = **P4.4**，`CMPPS` 分时选 A/B/C 相）
   + `CMPO_S=1`（输出到 P4.1）做无感换相，并且把 `IO_P44` 与 `IO_P45` 都初始化成高阻。
4. **本板前级就是为此设计的**：每相 33k/4.7k 分压（R7/R8 等）后由 R13/R14/R15 三个
   10k 合成**虚拟中性点**，该节点接 U1 **pin 30**；比较器输出 pin 31 直接驱动 LED1。
   若 CMP- 不可用，这套星形网络没有任何存在的理由。

**判定实验（`DIRECT_APP_B1_PROBE=1` 构建，无需改板、无需示波器、无需注入电压）**：

- **测什么**：用手转电机，看比较器能不能"看到"反电动势的过零。转起来的转子会在每相
  绕组上感应出反电动势，三相各自围绕虚拟中性点上下摆动，所以被选中的 `CMP+` 每电周期
  相对 `CMP-` 穿越两次。固件只做一件事：**统计 `CMPRES` 的翻转次数**。
- **为什么这样比注入直流量可靠**：
  1. 不需要认焊盘——三相全部由固件轮询，映射错也藏不住；
  2. 注入 5 V 是**共模**信号，被虚拟中性点完整抵消（这就是前面几轮"全灭"的原因）；
     反电动势是**差模**的，不会被抵消；
  3. 悬空引脚只会拾取噪声，静止时也可能读数乱跳。所以判据不是"有没有翻转"，而是
     **"静止时安静、转起来才翻转"** —— 这是区分"真信号"和"浮空噪声"的关键。
- 固件行为：
  - 上电先给 **3 次快闪**（80 ms 亮/灭），表示探针在跑；
  - 然后每轮约 0.5 s，把 `CMPPS` 0→1→2 各观察 16 个 10 ms 窗口（共 48 个窗口），
    每个窗口内只要 `CMPRES` 变化过一次就计 1 个沿；
  - **本轮沿数 ≥ 8** ⇒ LED **常亮**；否则 ⇒ 每秒一次 **60 ms 短亮**（"我还活着"）。
  - `CMPCR2 = 0x40`：`DISFLT=1` 关掉 0.1 µs 模拟滤波、`LCDTY=0` 关掉数字滤波，
    否则手转这种几十 Hz 的信号会被滤掉。
  - `CMPCR1 = 0x80` = **只置 `CMPEN`，`CMPOE=0`**，P4.1 继续由固件驱动 LED。
  - 探针构建**永不放行电机**（`directAppMotorEnablePermitted()` 直接返回 0），
    栅极全低、`ENABLE=0`，转电机不会产生任何驱动。
- 操作：
  1. 烧探针 HEX，**电机接上**（这次必须接着，反电动势要靠它产生）；母线可不加电，
     但 MCU 要供电；
  2. 先看：静止时 LED 应该是 **每秒一次短闪**（安静）；
  3. **用手快速、连续地转电机**（越接近额定转速越好，手转约 2–5 转/秒）；
  4. 观察转动过程中 LED 是否变成 **常亮**，停手后是否退回每秒短闪。
- 判定：

  | 现象 | 含义 | 结论 |
  |---|---|---|
  | 静止 = 每秒短闪，转动 = 常亮，停手 = 退回短闪 | 反电动势被比较器正确看到 | **B1 通过** |
  | 静止也是常亮 | 输入悬空/拾取噪声，不是真信号 | 该 `CMP+` 没有接到绕组（映射或分压问题） |
  | 转得再快也一直是每秒短闪 | 三个 `CMP+` 都看不到反电动势 | 模拟通路断开，见下方"出路" |
  | 上电没有 3 次快闪 | 程序没跑 | 供电/烧录问题，不是 B1 结论 |

- **手转速度的物理限制**：手转约 3 转/秒时，7 对极电机的电频率约 21 Hz，反电动势幅值
  只有额定的 3/40 左右（几伏的几分之一，经 4.7/37.7 分压后是几十 mV 量级）。
  探针构建里 `CHYS = 00`（0 mV 迟滞，最灵敏）。若手转时读数抖动，可改成 `CHYS = 01`
  （10 mV 迟滞）抑制噪声；仍然判不出来就用**电钻**带动（电钻能把转速拉到几百转/秒，
  反电动势幅值足够大）。**不要**为了这个实验去给电桥加电。
- 若静止安静、转动常亮：顺手把结果记下来——这也是后面正式过零换相（方案 A）能工作的
  直接证据。


**若步骤 A 判定失败（B1 成立）的出路**：改板（把虚拟中性点接到真正可用的 CMP- 引脚，
或把三相 BEMF 改接到 ADC 通道——注意 P4.6/P5.0/P5.1 **不是** AI8051U 的 ADC 通道，
所以“ADC 软件过零”在本板上也要改板）；或换有 P4.4 的封装/型号。

**当前状态：已完成，判定通过。** 探针构建 `0 Error(s)`、默认关闭（`DIRECT_APP_B1_PROBE 0`）。
2026-10-19 上机：电机接上、电桥未加电，只给 MCU 供电，手转电机——
**静止时每秒一次 60 ms 短亮，转动时 LED 常亮，停手后退回短亮**。即"静止安静、转动才翻转"，
说明虚拟中性点确实送到了比较器负端（pin 30 / P4.4），反电动势过零可以被看到。
（`CMPCR2=0x40`、`CHYS=00` 下测的，与 §4.1.2 的正式路径滤波设置不同。）

因此 `DIRECT_APP_B1_COMPARATOR_CLOSED` 已在 `../Inc/direct_app.h` 置 **1**。

**这次判定没有回答的部分**（不要当成已验证）：

- 只证明了"至少有一路 `CMP+` 能看到反电动势"，**没有逐相确认** P4.6/P5.0/P5.1 与
  A/B/C 的对应关系。现行映射来自网表 + 手册（pin 32 = A_BMEF ⇒ P4.6 = `CMPPS 0`；
  pin 25 = B_BMEF ⇒ P5.1 = `CMPPS 2`；pin 24 = C_BMEF ⇒ P5.0 = `CMPPS 1`），
  第一次带电机换相时用"能正常起转"和"某一相缺失时换相失败"来复核。
- 没有测过任何过零延迟/滤波相位（见下面第 6 条）。

**B1 已关闭后，零交叉路径的启用状态**（方案 A 已实现）：

1. `DIRECT_APP_B1_COMPARATOR_CLOSED` 已置 1（`../Inc/direct_app.h`）。这一步只是**把代码
   编进去并与 map 核对**，不代表已标定。
2. 重新构建并检查 map：应出现 `FF00ABH ?PR?IV?21`（向量地址 `00ABH`）与
   `?PR?CMP_ISR?_?STC8051U_IT`，且**不得**出现 `?PR?IV?41` —— 见 §4.1.2 的实测表。
   `python3 tools/verify_direct_app.py` 的 `B1` 检查覆盖这两个不变量。
3. 之后只有**同时**满足：`DIRECT_APP_BLOCKERS_OPEN == 0`（所有 Bx 都已关闭）、
   `DIRECT_APP_MOTOR_ENABLE_ACK=1`、nFAULT 为高，
   `main()` 才会在开 20 kHz 中断之前调用 `directAppEnableComparatorZeroCross()`：
   `CMPEN=1`、`CMPOE=0`、`CMPEXCFG=0x00`（开机初值，之后每步由 `phaseouts.c` 改）、
   `CMPCR2=41`；此时 `PIE=NIE=0`，中断仍未使能。
4. 过零边沿由既有算法挂载：`PeriodElapsedCallback()` → `enableCompInterrupts()`
   先 `CMPIF=0`，再按 `comp_edge_rising` 置 `PIE` 或 `NIE`（§4.1.2 的映射表）。
5. **P4.1 全程仍是 LED1**：`CMPOE` 恒为 0，`P4INTE` 永不使能；P4.1 口中断在 C251 中
   根本不可编码，所以不存在“忘了屏蔽”以外的第二形态。
6. **未标定（必须先做台架实验才能谈“过零工作”）**：
   - `CMPCR2` 的 LCDTY=41 数字滤波 + 模拟滤波带来的过零延迟，与 AM32 `filter_level`
     的交互；
   - `CMPIF` 是“越过阈值即置位”还是“过滤波后置位”（决定 ISR 时间戳含义）；
   - 比较器中断响应（含 C251 中断入口/现场保存）相对相电压实际过零点的总延迟；
   - 上述延迟与 24 kHz PWM、提前角 `advance`/`waitTime` 的匹配。
   量法：双通道示波器同时看相电压与一个在 ISR 里翻转的诊断脚；
   诊断脚在标定构建里加，标定后删除（注意 `CMPOE` 必须保持 0，不能用 P4.1 观察 CMPRES）。

### B2 — 系统时钟已在固件内固定为 40 MHz，但尚未实测

旧实现启动了 PLL/IRC48M 并让 PLL 作高速外设时钟，却**从未写 `IRTRIM/IRCBAND/CLKDIV`
选择主频**，`MCKSEL/MCK2SEL` 保持复位值 ⇒ CPU 频率等于 STC-ISP 下载时写入的 IRC
频率，而不是一个由固件保证的值；参考工程 `CLOCK(35000000)` 与
`CPU_FREQUENCY_MHZ 40` 也互相矛盾。

现在的 `configSystemClock()`（`../Mcu/8051u/Src/peripherals.c`）改为纯内部 IRC：

| 步骤 | 写入 | 作用 |
|---|---|---|
| 选源 | `CLKSEL = 0x00` | `MCKSEL=00`（HIRC）、`MCK2SEL=00`、`HSIOCK=0`（HSCLK=MCLK）、`CKMS=0` |
| 关 PLL/USB | `USBCLK = 0x00`、`IRC48MCR = 0x00` | `ENCKM=0`、`ENIRC48M=0` |
| 等 HIRC | `HIRCCR = 0x80`，轮询 `HIRCST` | 频段切换前确认振荡器稳定 |
| 装校准值 | `CLKDIV=0x04` → `IRTRIM=CHIPID18` → `VRTRIM=CHIPID24` → `IRCBAND=(IRCBAND&0x3C)\|0x03` → `CLKDIV=0x00` | 40 MHz 在 44 MHz 频段；顺序按手册 §9.4.1，切换期间先 /4 防止超频 |
| 外设时钟 | `HSCLKDIV=0`、`TFPU_CLKDIV=0`、`DMAIR=0x3E` | HSCLK=SYSCLK；TFPU 用系统时钟而非 PLL（`0x3F` 是 HSCLK） |
| 测试输出 | `MCLKOCR = DIRECT_APP_MCLK_OUTPUT_DIV & 0x7F` | 默认 0=关闭；设为 40 时 P4.7 输出 1 MHz |

`CHIPID18` 是出厂 40 MHz 的 `IRTRIM` 校准值，`CHIPID24` 是 44 MHz 频段的 `VRTRIM`；
因此固件不再依赖 ISP 的“IRC 频率”选项。`targets.h` 还加了
`#if CPU_FREQUENCY_MHZ != 40 #error`，防止只改主频宏却忘了换校准值。

**仍然未关闭的原因**：以上只证明“配置是确定的”，没有证明“芯片实际跑在 40 MHz”。
出厂校准典型误差 ±0.3%，全温范围约 −1.35%～+1.30%，而且频段/校准值是否与手上这批
芯片匹配只能在板子上确认。影响面：PWM 24 kHz、UART1 500 kbaud、`delayMicros/
delayMillis`（TMR3 预分频按 40 MHz 算）、`IAP_TPS`、PID/换相时序常数。
首个上机样品（本次构建）已确认固件跑到安全待机循环：P4.1 出现心跳灯（§5.6），
但那只是“在跑”，不是“跑在 40 MHz”。

**解除条件（由易到难）**：
1. **秒表粗判**（无需仪器）：心跳灯为 2 Hz 方波，量 10 个周期应 ≈ 5.0 s；
   偏差 >10% 即说明主频/TMR3 时基与 40 MHz 不符（§5.6）。
2. **示波器**：在 Keil 的 Define 中加入 `DIRECT_APP_MCLK_OUTPUT_DIV=40` 重新构建，
   测 **P4.7 = 1 MHz**（或直接测任一 PWM 相端：24 kHz，周期 41.67 µs），误差应在
   ±1% 内；同时确认 UART1 500 kbaud 收发正常。测完必须把该宏改回 0
   （生产固件不在 P4.7 上输出时钟）。
3. 若实测偏差超限，可改用板上 40 MHz 晶振
   （`XOSCCR`：`ENXOSC=1`、`XITYPE=1`、`GAIN=1`、`XCFILTER=00`，待 `XOSCST` 后
   `MCKSEL=01`；`P5.6/P5.7` 需设为高阻输入）后重测。

### B3 — 板上没有可用的油门输入脚

- P1.1（参考移植的选择）在网表中未连接；
- P1.6/P1.7 是双 MCU 共用 CN3 总线，必须保持数字；
- 仅有 P3.0/P3.1（每路独立排针 U4/U8）可用，且是 UART1。

因此 `THROTTLE_PWM_INPUT_WIRED=0`，`UN_PWMB_Init()` 不配置 PWM 捕获；
参考移植的 “UART1 DShot” 测试结论为未成功，本目标**不声明**支持 DShot/PWM 输入。

### B4 — 电流采样未同步、未标定

见 §3 末。不得据此声明过流保护。

### B5 — CN3 总线为双 MCU 共享且协议未实现

`CTRL_TX` 由两路经二极管并接到 CN3.1，`CTRL_RX` 经 100R 同时驱动两片 MCU 的 P1.6；
二极管只避免电气硬冲突，逻辑上同时发送仍会互相干扰。本目标不实现该总线协议，
也未在它在上面发现任何配置/油门约定。

---

## 7. 明确未支持 / 不声明的功能

- DShot（任何速率）/ 双向 DShot / EDT：**未支持、未测试**；虽有 `ushot.c` 与
  `UN_UART_Init()`，但本项目不声明可用。
- PWM/Servo 油门捕获：板上无对应引脚（B3）。
- 串口配置协议（CN3）：未实现（B5）。
- 过流、过压/低压、堵转、温度保护：**不声明**（B4；低压/温度相关代码沿用参考实现，
  未在本板验证）。
- 遥测/诊断输出：当前 Direct App **不发送**任何遥测/诊断帧——`telem_UART_Init()`
  与 `kiss_telemetry.c` 的 TX DMA 路径均被编译期跳过，`directAppSafeIdleLoop()`
  不调用 `makeTelemPackage()`/`send_telem_DMA()`。`Src/kiss_telemetry.c` 中的帧为
  自定义 float 诊断帧，**不得**在未证实协议确实属于 KISS 前称为 “KISS 标准遥测”；
  UART1 仅保留为独立排针接口，DMA TX 恢复需等 Keil map 确认。
- 外部 40 MHz 晶振：板上装有两颗 X1/X2，但本固件不使用（B2）。P5.6/P5.7 保持
  准双向默认模式，未被配置为振荡器。
- USB：不使用（UCAP pin 29 无外部电容，手册允许“USB 不用则不接电容”）。
- 电机运行本身：默认禁止（§1）。

---

## 8. 验收清单（对照 `.specs/2026-10-18-...md`）

| ID | 要求（spec 语义） | 状态 | 证据 |
|---|---|---|---|
| AC-01 | 隔离 Keil C251 工程与文档 | ✅ 静态+构建 | 工程 XML 有效、仅 DirectApp target、输出留在 target 目录；Keil C251 构建 0 error |
| AC-02 | reset/vector 地址 0，无 `INTVECTOR(0x1000)`/`0xFF1000` | ✅ 构建验证 | `IROM(0xFF0000-0xFFFFFF)`、`CLOCK(40000000)`；`configSystemClock()` 用 `CHIPID18/24` 把 HIRC 固定到 40 MHz；map：`?CO?start251?4 @FF0000` = `02 27 10` → `?C_C51STARTUP @FF2710`；向量 1(TMR0)/20(TMR4)/21(CMP)，无 41（见 §4.1.2）；HEX 带 `:0200000400FFFB` 基址 |
| AC-03 | 删除 bootloader device-info probing 与跳转初始化 | ✅ 静态 | `checkDeviceInfo()` 已删；`initAfterReset()` 无 RSTFLAG 握手 |
| AC-04 | 保留 `0xFFF800` EEPROM 并安全首启初始化 | ⚠️ map 通过/待上机 | 保留区/IAP 范围校验、blank/invalid EEPROM disarm 已静态修正（verify 201 项，0 fail）；map 确认镜像止于 `0xFF40F3`、未侵入 `0xFFF800+`；仍需上机确认 IAP |
| AC-05 | 板级映射：PWM/BEMF/neutral/ENABLE/nFAULT/ADC/CN3/UART1 | ✅ 静态 | 网表引脚与 `targets.h` 映射一致；硬件上电仍需验证 |
| AC-06 | ADC 通道/索引/换算 | ⚠️ 静态 | CH0=P1.0、CH14=P0.6、CHSW0/1、slot 0/1、`adc_layout_ok`；缩放未标定，电流采样异步，不声明保护；map 证实 DMA buffer 在 `0x10000+`，DMA 路径继续禁用 |
| AC-07 | 安全栅极/PWM/驱动初始化 | ⚠️ 仅静态 Fail-safe | `directAppInit()`/`directAppSafeOutputs()` 与 nFAULT 检查已实现；PWM/CMP/EXIT3/P3.7 安全初始化已修正；初始化安全改动已加，但未测硬件 |
| AC-08 | throttle/config/telemetry 接口分离 | ✅ 静态 | `THROTTLE_PWM_INPUT_WIRED=0`；P1.6/P1.7 高阻；UART1 P3.0/P3.1 单独使用 |
| AC-09 | 未支持功能与分级验证清单 | ✅ | README §6 B1-B5 与 §7 已记录 |
| AC-10 | 独立审查与阻塞记录 | ⚠️ 未完成 | 本报告记录 blocker；B2–B5、时钟、GPIO/CMP 初始化窗口未解决，需硬件补证（B1 已于 2026-10-19 上机判定通过）。DMA 地址模型已由 map **证实为不兼容**（见 §4.1.1）；B1 的比较器过零路径已实现且由 map 证实向量 21 可链接/向量 41 不出现（§4.1.2），但时序未上机标定 |
| AC-11 | 静态/构建检查 | ⚠️ 构建通过/待上机 | `tools/verify_direct_app.py`：201 项，0 fail，4 warn（3 项为已证实的 DMA 地址越界，1 项为相关风险提示）；Keil C251 构建 0 error / 118 warning |

---

## 9. 仍需在硬件上完成（构建已在 Wine Keil C251 完成）

1. **构建**：已执行（§4.1.1），0 error；剩余告警均为上游代码继承项（`register` 被 C251 忽略、
   未调用段、16 位 `int` 截断）。其中两处值得后续清理但当前不可达：
   `functions.c` 的空 `get_timer_us16()`（无返回值、未被引用）与 `main.c` 的
   `#if DRONECAN_SUPPORT`（未定义宏，C251 报 C322 但按 0 求值）。
2. **DMA 路径恢复验证**：map 已证实 `adc_dma_buffer=0x010000`、`dma_buffer=0x010108`、
   `aTxBuffer=0x010188` 都超出 16 位 DMA 地址寄存器范围。恢复 DMA 前必须先把这些
   buffer 用 `_at_` 固定到 DMA 可寻址区（参考 SeekFree 例程用 `_at_ 0x800`），
   并在硬件上验证写入位置正确；在此之前 `adc.c`/`peripherals.c` 的 DMA 初始化保持编译关闭。
3. **时钟实测**（B2）：重新构建时在 Define 中加 `DIRECT_APP_MCLK_OUTPUT_DIV=40`，
   测 P4.7 应为 1 MHz（或测 PWM 相端 24 kHz）；确认后把宏改回 0。
4. **B1 判定实验：已完成（2026-10-19 通过，见 §6 B1）**。手转电机时比较器输出
   静止安静、转动常亮，证明虚拟中性点确实到了 CMP-。`DIRECT_APP_B1_COMPARATOR_CLOSED`
   已置 1，比较器过零路径（向量 21）编入默认构建；**先做下面第 7 项的延迟标定**再谈运行。
   仍未回答：CMP+ 的逐相映射（P4.6/P5.0/P5.1 ↔ A/B/C）只能靠“能否起转”复核。
5. **上电首检（禁止接电机，或至少不接电机电源）**：
   - 万用表：P3.5 应为 0 V；P0.0–P0.5 应为 0 V（推挽低）；
   - LED1（P4.1）2 Hz 心跳灯（每 250 ms 翻转，TMR3 时基）⇒ 固件在运行；可用秒表量 10 个周期 ≈ 5.0 s 粗验主频（B2，见 §5.6）；**B1 已关闭，必须确认 P4.1 仍是心跳灯**（`CMPOE=0`，见 §4.1.2）；
    - UART/ADC DMA 当前关闭：不应期待遥测帧或采样值；只有 P4.1 状态灯和看门狗可观测；
    - Keil map 确认 DMA 地址映射、并由工程师恢复 DMA 后，才测试 UART、VBUS 分压和电流零点；
   - 读 DRV8320H nFAULT（P3.3）在 5 V 供电下应为高。
   - **2026-10-19 示波器实测（默认构建 `d78398e`，仅 5 V 逻辑供电、母线未加电、未接电机）：
     P4.1 周期 499.636 ms（均值，100 个周期，σ=62.8 µs）、2.00146 Hz、占空比 50.000 %、
     高电平 2.97 V、下降沿 90→10 % 为 5.7 ns；P3.5 `−5 mV`（PKPK 56 mV）；
     P0.0 `2 mV`（PKPK 48 mV）；P3.3 `4.93 V`（MIN 4.86 V）。四项首检全部通过。
     记录与截图见 `bench/2026-10-19-scope-safeidle/`。**
     P4.1 高电平偏低（2.97 V 而非近 5 V）当时被判为**待复核**（已由下面 2026-10-20 的复测定性）。
   - **2026-10-20 第二次上机（同一镜像、未重烧，`bench/2026-10-20-scope-heartbeat-and-rails/`）**：
     50 s 帧 99 个周期，均值 499.849 ms（+0.030 %）、σ=48.6 µs、占空比 50.0001 %，
     周期全部落在 499.748–499.980 ms ⇒ **无 250/750 ms 级异常间隔，50 s 内没有复位**；
     P3.5 = −33 mV、P0.0 = 0 V（均在中位与 1 LSB 内）、P3.3 = 4.90 V。
     **新增瞬态筛查**：在 1.0 V（DRV8320H 的 VIH = 1.5 V 与 VIL = 0.8 V 之间）挂单次边沿触发
     各等 60 s，`ENABLE_1` 上升、`AIN_H_1` 上升、`nFAULT_1` 下降**均未触发** ⇒ 三个安全网络
     在 60 s 内从未跨过逻辑阈值，比"平均值为 0"强。
     **P4.1 的 2.97 V 已定性**：0.2 V/div 精测 2.975 V（LSB 6.67 mV），250 ms 高电平全程平坦
     （100 ms 内末减首 −0.7 mV）；而上升沿 5.73 ns 需要 4–8 mA 瞬态驱动电流，与"推挽口静态
     撑不住 3 mA"互斥。故该点**几乎肯定是 LED 阴极 / R25 一侧的节点电压**
     （`2.975 V / 1 kΩ = 2.98 mA`，LED 压降 1.96 V；下降沿后还有 `1 kΩ × 30 pF ≈ 30 ns` 的尾巴），
     **不是引脚电平**。⇒ "弱上拉/准双向口"的怀疑撤销，但**推挽也未被证实**，
     **P0.x 的推挽强度仍视为未验证**。判别只需万用表直测 U1 pin 31：≈4.9 V 即夹点在电阻侧。
6. **只有上述全部通过并解决 B2–B5 后**（B1 已关闭），才允许逐个把
   `DIRECT_APP_Bx_*_CLOSED` 与 `DIRECT_APP_MOTOR_ENABLE_ACK` 置 1，
   每次只放开一项并重做安全测试（建议先低压、限流电源、堵转状态验证）。
7. **比较器过零时序标定（B1 已关闭、运行电机前；全部为未验证项）**：
   - map/上电核对：默认构建在 map 里有 `FF00ABH ?PR?IV?21`、无 `?PR?IV?41`；P4.1 仍为 2 Hz 心跳灯。
   - 示波器（双通道）：CH1 测相分压节点（三相 BEMF 分压后的 A/B/C 点）或虚拟中性点；
     CH2 测 ISR 诊断脚——注意 `CMPOE` 必须保持 0，比较器结果不能引到 P4.1，所以
     标定构建要在 `CMP_IRQHandler` 里临时加一次 GPIO 翻转（标定后删除），
     量“相电压过零 → 中断入口”的延迟。
   - 标定 `CMPCR2` 的 LCDTY=41 数字滤波（改小/改大做对照）与 AM32 `filter_level`
     的交互；确认 `CMPIF` 的置位时机（阈值即置位 vs 滤波后置位）。
   - `CMPIF` 清零时机专项：分别试“ISR 末尾清”（现状）与“只由
     `enableCompInterrupts()` 在挂边沿前清”，用连续过零计数/示波器检查是否丢边沿
     或重复中断。
   - 核对低速轮询（`old_routine`）→ 中断模式的切换在比较器路径下不产生重复/丢失
     过零（用 `zero_crosses` 计数与示波器对照）。
   - 上述全部通过前，**不得声明“过零已工作/无感换相可用”**。
8. **中断优先级与定时器时间基（修复已应用，运行行为待上机验证；见 §4.1.3 与清单 D 节）**：
   - 优先级：`PT0H=1; PT0=1;`（TMR0 级别 3）与 `PCMPH=1; PCMP=0;`（比较器级别 2）
     已写进代码，复刻参考实现的 3/2/0；**必须上机验证不溢栈**。
   - 20 kHz 主环耗时：用空闲 GPIO 翻转实测，必须显著 < 50 µs。
   - PWM 时钟：`PWMA_Init()` 已显式写 `PWMA_CLKDIV = 0x00`；实测相端周期应为 41.67 µs（24 kHz）。
   - 时间基：`TM0PS`/`TM1PS` 已一起改成 `CPU_FREQUENCY_MHZ - 1`（1 µs/tick，与上游 µs 常量一致），
     第一次带电机时用已知转速核对换相间隔没有溢出（上限 65.5 ms）。

---

## 10. 静态自检

```bash
python3 firmware/DirectApp/tools/verify_direct_app.py
```

检查内容：工程文件的 `INTVECTOR`/保留段/时钟、`targets.h` 的引脚与通道定义、
`adc.c` 的通道与槽位一致性、`main.c` 无 bootloader 依赖、栅极默认低电平路径、
EEPROM 保留区与 IAP 范围校验是否存在，以及 B1 比较器过零路径（向量 21/41、
`PIE`/`NIE`/`CMPIF`、`CMPOE` 保持 0、map 中必须出现 `?PR?IV?21` 且不得出现 `?PR?IV?41`），
外加中断优先级（`PT0`/`PCMP`）与 TMR0/TMR1 时间基的回归检查。
**它不能替代编译与上机验证。**
最近一次运行结果：`201 checks, 0 failure(s), 4 warning(s)`（默认构建，B1 已关闭；
警告均为已证实的 DMA XDATA/16-bit 地址映射及风险提示，待 Keil map 和
C251 指针模型复核）。
