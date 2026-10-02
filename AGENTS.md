# Repository Guidance

AM32 2.21 固件移植到 **AI8051U-34K64-QFN48**，跑在五寸六旋翼**双路 BLDC
电调**上。硬件依据是 `docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel`。

## 需求与设计

| 文件 | 内容 |
| --- | --- |
| `.specs/2026-09-29-am32-ai8051u-port.md` | 需求契约（硬性约束、验收标准、边界条件） |
| `.specs/2026-09-30-am32-ai8051u-design.md` | 移植设计书（硬件事实、C251 纪律、HAL 契约、串口协议逐字节定义） |

**改代码前先读设计书。** 里面记着几处「看起来是 bug 其实是刻意」的决策，
以及几处已经踩过一次的坑。

## 核心原则

- **电机控制逻辑逐字移植。** 换相、爬升、制动、方向、PID、限压、限流、
  无感闭环、启动保护、失效保护 —— 改 PID 增益、改换相时序、改状态机判据、
  改符号方向都算违规。允许动的只有：寄存器名、类型宽度、延时实现、HAL 调用名。
  每一处偏离都要有一行注释说明**为什么能不同**。
- **参数是编译期常量。** 不做 bootloader，不做参数 EEPROM 多次烧录。
  `app/Mcu/8051u/Src/eeprom.c` 里的 `default_settings[192]` 就是全部参数。
- **C251 的 `int` 是 16 位。** 上游 AM32 写给 ARM GCC，`int` 天然 32 位。
  宽度敏感处一律显式 `uint32_t` / `int32_t`，常量乘法带 `UL`。
  `warning C209: integral size mismatch` 每一条都要处理，不要当噪声。

## 结构

```
app/
  Inc/            AM32 移植的公共头 + targets.h（本板全部硬件常量）
  Src/            AM32 移植的公共源（main.c 是上游 main.c 的移植，2000+ 行）
  Mcu/8051u/      AI8051U 硬件层：换相、比较器、ADC、串口、栅极驱动硬保护
  target/A|B/     每颗 MCU 一份 esc_node.h，决定自己是 A 路还是 B 路
  libraries/      Seekfree AI8051U SDK（逐飞科技 V1.2.4，vendored，只读）
  AM32_AI8051U.uvproj
tools/
  build-app.sh    构建两个 target
  flash-app.sh    经 stcgal 串口 ISP 烧录
  setup-stcgal.sh 首次装带 AI8051U 型号补丁的 stcgal
docs/ref/         参考工程副本（AM32 上游 / Icey7122 旧移植 / Seekfree SDK），
                  不参与构建
```

## 硬件要点

- **两颗 AI8051U**（U1 / U5），各带一路 DRV8320HR + INA180A2，各驱动一台电机。
  跑的是同一份固件，靠 `ESC_NODE_ADDRESS` 区分。
- **相位 PWM = P0.0–P0.5**，正好是 PWMA 的三对互补输出（`PWMA_PS = 0x55`）。
  死区由 `PWMA->DTR` 硬件插入，**不是**软件算的。
- **换相后写 CCER 必须发 COM 事件**（`EGR = 0x20`）。`CR2.CCPC = 1` 把这些位
  变成预装载，不发 COM 事件新使能位根本不生效。`generatePwmTimerEvent()`
  用的是 `0x01`（UG），语义不同，不可混用。
- **零交叉走硬件比较器**：CMP+ 选浮空相（P4.6 / P5.0 / P5.1），
  CMP− 选 P4.4（与 P4.5 共用焊盘，即网表的合成中点 `V_NEUTRAL_1`）。
  读 `CMPRES`，比较器自身中断（向量 21）。
  ⚠ 手册 p.579 写「LQFP48 没有 P4.4 口，负端只能选内部 1.19V」——
  **这句对封装引脚命名成立，对通路不成立**。参考工程
  `docs/ref/Icey7122_AM32_AI8051U/.../docs/pcb/kicad/Am32stc8051u.kicad_pcb`
  的焊盘网络证明它接法与我们一致且能跑。以参考板实测为准。
- **`LED1` 是低电平点亮**：阴极接比较器输出 P4.1，阳极经 R25 接地。
  LED 亮 = 比较器输出为 0。别看反。
- **`ENABLE_1` 经 R17（10k）下拉到 GND**，`nFAULT_1` 经 R16（10k）上拉到 5V。
  硬件已经保证复位瞬间驱动器关断，不依赖固件。
- **ADC 只有 P0.x 和 P1.x**（通道 0–15）。BEMF 脚不是 ADC 输入脚，
  所以 BEMF 只能走比较器，没有 ADC 退路。
- **控制总线 = UART1 重映射到 P1.6/P1.7**，`S1_S` 在 **`P_SW1`**（b7:b6=10），
  **不在 P_SW2**。不是 UART4 —— UART4 在这颗片上只有 P0.2/P0.3 和 P5.2/P5.3，
  P0.2/P0.3 被 B 相 PWM 占用。
- **标度**：`VOLTAGE_DIVIDER = 80`（= 分压比 × 10，33k:4.7k → 8.021）、
  `MILLIVOLT_PER_AMP = 50`（INA180A2 × 1mΩ）、`ADC_MILLIVOLT_REF = 5000`
  （VCC 是 5V 不是 3.3V）。填错 `VOLTAGE_DIVIDER` 不会只是读数偏大，
  **会把低压保护静默关掉**，见 `app/Inc/targets.h` 里的推导。
- **IRAM 只有 2KB。** 大数组（正弦表等）放 `code` 段。
- **时钟没有运行期 fallback，这是刻意的。** 晶振起不来时**不切** IRC，
  停在复位默认时钟、功率级永不放行、P4.1 打「两短一长」故障码。
  降级到 IRC48M 不安全：40→48 是 +20%，而 PWM ARR、换相计时器分频、
  延时系数、波特率全是**编译期**按 `CPU_FREQUENCY_MHZ` 算死的，带着错
  时基驱动三相桥是炸机。Icey7122 参考工程正是栽在这里（跑 IRC48M 却按
  40MHz 算）。台架上没晶振就重新编译 `ESC_CLOCK_SOURCE = ESC_CLOCK_IRC`，
  `CPU_FREQUENCY_MHZ` 会自动跟着变成 48。

## Build

```bash
tools/build-app.sh              # 两个 target 全量重建
tools/build-app.sh AM32          # 只建 A 路（节点 1）
```

| target | 节点 | OutputName | 烧到 | 基线 |
| --- | --- | --- | --- | --- |
| `AM32` | 1 | `AM32_AI8051U.hex` | U1（A 路） | `0 Error(s), 32 Warning(s)` |
| `AM32_B` | 2 | `AM32_AI8051U_b.hex` | U5（B 路） | `0 Error(s), 32 Warning(s)` |

默认调试串口版 code=18424 const=1747（普通直烧、无 P3 波形），
关闭调试串口的诊断版 ESC_BRINGUP_LED=1 是 code=15048 const=1372，
34KB 程序区用了 44%，余量约 14KB。

33 条 Warning 全是 **L16**（未调用段，删掉的 DroneCAN / 刷机 / 刷子分支 /
没用的定时器重载桩）和 **L30**（向量槽重叠，调试串口新增 16/19 两个向量槽）。
都非致命，不要追。
**编译期零 warning** —— 有新的就说明出问题了。

`ESC_NODE_ADDRESS` 走 `app/target/{A,B}/esc_node.h` 而不是编译宏：
C251 命令行不接受 `-D`（试过 `INTVECTOR(0x0000) ESC_NODE_ADDRESS=2`，
报 `UNKNOWN CONTROL`），所以两个 target 的 `<IncludePath>` 首项不同。

### 不要动这些 `.uvproj` 设置

| 设置 | 值 | 为什么 |
| --- | --- | --- |
| `MemoryModel` | **3** | 改成 4 会换成 `C2SXS.LIB` 并报 `?C_C51STARTUP` 段错误 |
| C251 `MiscControls` | `INTVECTOR(0x0000)` | 见下 |
| L251 `ReserveString` | `0xFF0003-0xFF1003` | 给向量表留位 |
| `Optim` | **7** | 20kHz 中断的 CPU 预算靠它 |
| `CLOCK` | `40000000` | Seekfree 模板里写的是过时的 35MHz |

⚠ 复制 target 块时**不能裸搜 `'    </Target>\n'`**：`<TargetOption>` 内部
有个 10 空格缩进的同名嵌套 `<Target>`（uVision 的 target 选择器），
子串匹配会命中它，把文件写坏。要用 `'\n    </Target>\n'` 锚定换行+缩进。

## Interrupt vectors

`INTVECTOR(0x0000)`：向量 *n* 落在 **程序基址 + 8n + 3**。厂商头
`stc8051u_32bit.h` 的标注可反证（`INT0_VECTOR 0 //0003H`、
`DMA_ADC_VECTOR 48 //0183H`，每个都等于 8n+3）。

**本工程全部向量落在 0..31 内，因此不需要任何汇编跳板**：

| ISR | 外设 | 向量 | 地址 | 优先级 |
| --- | --- | --- | --- | --- |
| `COM_TIMER_IRQHandler` | TMR0 换相定时 | 1 | `0xFF000B` | **3**（最高） |
| `CONTROL_UART_IRQHandler` | UART1 收油门帧 | 4 | `0xFF0023` | 1 |
| `ADC_IRQHandler` | 电流/电压采样 | 5 | `0xFF002B` | 1 |
| `DEBUG_UART_EXTI_VECTOR_IRQHandler` | P3.0 起始位 | 16 | `0xFF0083` | 1 |
| `DEBUG_UART_TIMER_VECTOR_IRQHandler` | TMR3 软件串口 | 19 | `0xFF009B` | 1 |
| `TWENTY_KHZ_IRQHandler` | TMR4 20kHz 主循环 | 20 | `0xFF00A3` | 2 |
| `CMP_IRQHandler` | BEMF 零交叉 | 21 | `0xFF00AB` | **3**（最高） |

**换相链（CMP + TMR0）必须在 20kHz 循环之上。** 20kHz 循环只是累加计数器、
1kHz 门控跑 PID、占空比换算，抖几微秒没后果；而零交叉延迟直接是换相时刻
的误差，换相间隔本身才 50µs。原先排成「TMR4 最高 / CMP 最低」等于让零交叉
等整个 20kHz 循环跑完（延迟 10~45µs 随占用率浮动），已于 2026-09-30 修正。

C251 只接受 `interrupt 0..31`，超出会报 `error C168`。确实需要 >31 的
向量时才写 `.asm` 跳板，并在文件头写清核对方法
（`grep '?PR?IV?' app/Listings/*.map`，每个入口应等于 `0xFF0000 + 8n + 3`）。

**L30 警告是预期的**：链接器把每个向量当 8 字节槽，`LJMP` 只用 3 字节。
已核对向量槽内无代码，槽尾是 `0xFF`。改 C251 选项、增删向量前重新核对。

## Flash

```bash
tools/build-app.sh
APP_HEX=app/Objects/AM32_AI8051U.hex   tools/flash-app.sh   # U1
APP_HEX=app/Objects/AM32_AI8051U_b.hex tools/flash-app.sh   # U5
```

**没有 bootloader**，固件由 STC-ISP 风格的 BSL 直接写进 `0xFF0000`。
hex 是 `0x0000` 相对寻址（BSL 会整体加 `0xFF0000`），脚本会校验。
当前镜像落位随构建选项变化：无调试串口普通版约 `0xFF0000–0xFF4F46`，
P3 调试串口版 `0xFF0000–0xFF53FD`（载荷 17426 字节），关闭调试串口的
诊断波形版 `0xFF0000–0xFF500F`（载荷 16420 字节）；34KB 程序区仍有余量。

hex 里的空洞是**向量槽**：`INTVECTOR(0x0000)` 让向量 *n* 落在
`程序基址 + 8n + 3`，链接器给每个向量留 8 字节槽，`LJMP` 只写 3 字节，
剩下 5 字节不发记录。所以 `0x0003–0x000B`、`0x000E–0x0023` … 全是洞，
**不是镜像不连续**，不用管。

- 烧录接 **U4/U8**（P3.0/P3.1），**不要接 CN3**。CN3 是两颗 MCU 共享的
  飞控油门总线上电后跑的是固件不是 BSL。
- `-t 48000` 校准的是 **BSL 自己跑的那颗 IRC**，跟固件用外部 40MHz 晶振
  无关。填 40 是错的。
- 板子没有自动断电也没有复位键，必须手动断电上电。
- **不要传任何 `-o` 选项**：stcgal 会把芯片当前的「类保险丝」选项原样
  写回，不动 `clock_source` / `bsl_pindetect`。

## 上电阶段信标（bring-up LED）+ P3.0/P3.1 示波器心跳

板上唯一的指示灯 LED1 接的是**比较器输出** P4.1（低电平点亮），它
**不是心跳灯**：「灭」同时兼容「固件没跑（复位弱上拉）」和「固件在跑、
比较器输出高」两种情况，**无法回答固件到底跑没跑**。

`app/Inc/targets.h` 的 `ESC_BRINGUP_LED`（出厂 0）打开后：

| 脚 | 角色 |
| --- | --- |
| **P4.1**（LED） | 开机阶段信标，短闪次数 = 停在哪一步（`CMP_Init()` 被推迟到主循环前） |
| **P3.1** | 同一节奏，**给示波器看**（LED 只有两个状态，看不出长短） |
| **P3.0** | 主循环存活心跳，从 **20kHz 中断**分频出的 **8Hz 方波** |

打完信标再把 P4.1 交还比较器，恢复正常语义。

```bash
# 改一行
sed -i 's/^#define ESC_BRINGUP_LED  0$/#define ESC_BRINGUP_LED  1/' app/Inc/targets.h
tools/build-app.sh
# 用完记得改回 0
```

现成的诊断固件已备好，不用改代码：

```bash
APP_HEX=app/Objects/bringup/AM32_AI8051U_bringup.hex   tools/flash-app.sh  # U1
APP_HEX=app/Objects/bringup/AM32_AI8051U_b_bringup.hex tools/flash-app.sh  # U5
```

**读法：数开机时的短闪次数**（LED 或示波器看 P3.1 都行）

| 闪几下 | 停在哪 |
| --- | --- |
| **0** | 固件根本没跑（没烧进去 / 卡在 USB 下载模式 / 复位向量不对） |
| 1 | `main()` 入口（复位向量 + 启动代码 + 时钟全对） |
| 2 | `initCorePeripherals` 完成（**晶振起振了** + 定时器/PWM/ADC/UART 就绪） |
| 3 | 参数载入 + 控制总线自检报告已发出 |
| 4 | 进入主循环（中断全开，ESC 控制逻辑开始跑） |
| 之后 | P4.1 交还比较器，静态亮/灭都正常；**P3.0 出 8Hz 方波** |

**P3.0 有方波** = 20kHz 中断确实在跑（TMR4 分频对、中断没丢），
比「LED 亮着」有信息量得多。周期应为 **125ms**，不是就说明时基有问题。

⚠⚠ **本模式下必须把 U4/U8 上的 USB 转串口线拔掉再上电**：P3.0 是 ISP
的 RX 脚，转串口芯片的 TX 也在驱动它，本工程把 P3.0 配成推挽输出，两个
输出顶在一起会打架。出厂固件（=0）不碰这两个脚。

调试串口版 `code=15974 const=1452`；诊断波形版在关闭调试串口后为
`code=15048 const=1372`。两种配置都是
`0 Error(s), 32 Warning(s)`（L16=25 / L30=7）、**编译期零告警**。

### 这里踩过的坑

**① 第一版信标标定错了两个数量级，害得用户以为固件没跑。**
当时内层循环 200、短闪传 20，单位只有 4000 个 `_nop_()` ≈ 0.1ms，
**四个阶段全程 0.3ms** —— 肉眼绝不可能看见。教训：「闪得太快看不见」和
「压根没跑」在 LED 上**长得一模一样**，所以标定必须往保守偏。
现在 1 unit ≈ 75µs，短闪 100ms / 长闪 600ms，全程约 3.5s。

**② C251 不许空循环延时。** `for(j=0;j<600;j++){}` 会被判成死赋值报
C183 并**把整个延时优化掉**。必须用 `_nop_()` 这种真指令。

**③ C251 是严格 C89，函数体内声明必须全在语句之前。** 在
`TWENTY_KHZ_IRQHandler()` 里先写语句再写 `extern void tenKhzRoutine(void);`
会报 `error C25: syntax error near 'extern'`，并连带报
`C53: redefinition of 'tenKhzRoutine': different return types`（后者是假象，
改好前者就没了）。

**④ AM32 的早期信标必须先打开 `EAXFR`。** `initAfterJump()` 正常会把
`P_SW2.7`（`EAXFR`）置 1，但第一个信标刻意放在它之前；而
`GPIO_Mode_Out_PP()` 除了直接 SFR 的 `PnM0/PnM1`，还会写 `PnPU/PnPD/PnSR`
等 `0x7EFE..` 扩展 SFR。EAXFR 没开时这些写入会被硬件静默丢弃，代码没有
编译错误，P3.0/P3.1/P4.1 就会维持复位态高电平。普通 Seekfree `main()`
的时钟/端口前导已经先开 EAXFR，所以普通固件正常而 AM32 早期诊断不正常。
现在 `app/Src/main.c` 在 `escHeartbeatInit()` 前显式执行 `EAXFR = 1`；这段
只在 `ESC_BRINGUP_LED=1` 时编译，出厂固件路径不变。

**⑤ 阶段信标的长延时必须喂看门狗。** `initCorePeripherals()` 会开启看门狗，
而阶段 2/3/4 的信标总时长超过看门狗超时；如果 `beaconDelay()` 只忙等不喂狗，
固件会在信标中途复位，看起来像永远到不了主循环。现在每个外层延时单位都会
调用 `RELOAD_WATCHDOG_COUNTER()`；阶段 1 尚未开狗，调用也安全。

### 这里踩过的坑（串口全静默那一次，2026-10-03）

**① 8051 发送顺序必须是「清 TI → 写 SBUF → 等 TI」。**
反写成「等 TI → 清 TI → 写 SBUF」，而 init 刚清零 `TI`，第一个字符就永久卡在
`while(!TI)`，一次都没启动发送。症状是 TX 脚停在空闲高电平不动 ——
和「硬件没接、固件没跑」**完全一样**，白查了很久。

**② `PX4/PX4H` 是 TMR4 的，不是 INT4 的。**
厂商头 `stc8051u_32bit.h` 全文**没有 INT4 的优先级位**（`IP3/IP3H` 只有
`PI2S/PRTC/PS4/PS3`）。原来开 INT4 时写 `PX4 = 1; PX4H = 0;`，等于每次开调试串口
都改 20kHz 主循环的优先级，而 INT4 自己停在复位值 0 级。**写任何 `Px/PxH` 之前
先在厂商头里确认这一位属于哪个中断源。**

**③ 共用寄存器组的中断必须同级。**
8051 只在中断进入/返回时压栈/弹栈保存寄存器组，所以共用一组的中断必须有相同优先级。
原先 ADC（2 级）/INT4（0 级）/TMR3（2 级）都在 bank 3，INT4 被 ADC 抢占时寄存器被
踩烂，起始边沿检测彻底失效 —— 表现为「连首字节都发不出去」。本工程 7 个 ISR 只有
4 个寄存器组，只能靠调优先级让同组同级。**加 ISR 或改优先级后必须重核那张表。**

**④ 二分镜像必须是目标镜像的真子集。**
连错三次：级别 2 漏喂看门狗（板子每 314ms 复位）、漏调 `loadEEpromSettings()`
（20kHz 循环读到未初始化的 `eepromBuffer`）—— 测的是脚手架，不是被测代码。
写二分镜像前先和真实启动序列逐行 diff。

以上四条已沉淀为 `.skills/` 下的四个技能文件。

## 上电自检报告

`main()` 在 `loadEEpromSettings()` 之后调一次 `escSerialBootReport()`，
在控制总线上发一行 ASCII：

```
AM32-AI8051U node=1 clk=XTAL40MHz pw=0 nf=0 fw=2.21 ep=00
# no-signal = no KISS frame on CN3 yet
```

`node` 节点号 / `clk` 时钟源 / `nf` nFAULT 实时电平 / `ep` 本机那路 eRPM。

存在的理由：本工程没有 bootloader，板子上也没有状态脚，烧完一片空白板子
之后「什么都没发生」至少有五种可能 —— 没烧进去 / BSL 卡在 USB 下载模式 /
晶振没起振 / nFAULT 上电即低 / 总线收不到帧。这一行把后三种一次分开。

**局限（重要）**：UART1 已经重映射到 P1.6/P1.7，原生脚 P3.0/P3.1 不再接
串口，所以这行**在 U4/U8 上听不到**（那两脚是 ISP 口）。要看它得用调试器，
或者临时把 UART1 映回 P3.0/P3.1。它能区分 2/4/5，但不能单独回答
「固件到底在不在」—— 那要看 LED（正常静止 vs 两短一长故障码）。

## P3.0/P3.1 独立调试串口

当前默认 `ESC_DEBUG_UART_ENABLE=1`：

| 脚 | 角色 |
| --- | --- |
| **P3.0** | 软件 UART RX |
| **P3.1** | 软件 UART TX |

参数为 **19200 8N1**。UART1 仍保持在 P1.6/P1.7，飞控 KISS 控制总线不变。
调试串口启用后，P3.0/P3.1 不再输出 8Hz 心跳或阶段信标；
`ESC_BRINGUP_LED=1` 与 `ESC_DEBUG_UART_ENABLE=1` 不能同时编译。

上位机连接 U4/U8：USB-UART TX 接 P3.0，USB-UART RX 接 P3.1，GND 共地。

### 自检信标与握手（不按任何键也会出声）

上电后固件**每秒自己发一次**设备信息（电机空闲时）：

```text
AM32-AI8051U node=1 fw=2.21 clk=40M
```

主机发**任意一行**，固件先无条件回一条握手，再回该命令自己的应答：

```text
HS node=1 fw=2.21 clk=40M rx=5 echo=hello
```

这一条同时证明两个方向：`rx=`/`echo=` 说明 P3.0 收到且回显一致，
`node=/fw=/clk=` 说明 P3.1 确实在驱动。**只有信标没有握手 = 接收方向坏。**

一键自检（先只听 3s，再发一行 `hello`）：

```bash
python3 tools/debug-uart-smoke.py /dev/ttyACM0
python3 tools/debug-uart-smoke.py /dev/ttyACM0 --baud-probe   # 顺带排波特率
```

| 现象 | 结论 |
| --- | --- |
| 听到 `AM32-AI8051U ...` | 固件在跑，P3.1 正常 |
| 又收到 `HS ... echo=hello` | 双向都通 |
| 有信标、无 `HS` | 只有接收坏：查 P3.0 接线 / INT4 |
| 完全静默 | 固件没跑、波特率错，或探针 VCOM 没接到 P3.1 |

⚠ 发送走 **64 字节环形缓冲**，主循环不会被拖住。早期版本是「每字节自旋到
TMR3 移完 10 位」（19200 下 521µs/字节），一行 40 字符就是主循环停 21ms，
而且整字节期间 `EX4=0`、**RX 完全听不见** —— 每秒一次信标等于每秒 19ms
的接收盲区，主机在这窗口里发的命令被静默丢掉。现已缓冲化，RX 只在当前
那一帧期间让路。缓冲满时 `debugUartWriteByte()` 才退化为等待，且不丢字节。

⚠ TMR3 的中断优先级是**级别 2**（`PS3H=1, PS3=0`）。手册 §13.4.3 的位对是
`(PxH, Px)`，`10→2 级`。TMR3 位周期只有 52µs，而 20kHz 循环最坏占 27~55µs，
两者同为 50µs 量级 —— 同级时会被推迟超过一个位周期而错位。级别 2 能抢占
20kHz 主循环（抖几微秒无所谓），但仍低于换相链（CMP 与 TMR0 都是级别 3），
不碰零交叉时刻。

计数在 20kHz 中断里做（`debugUartTick()`），发送在主循环里做
（`debugUartService()`）。

可发送：

```text
?
status
```

`status` 返回节点号、armed/running、电压、过零计数和 UART1 合法 KISS 帧数。
软件串口使用 INT4 检测起始位、TMR3 逐位定时；T0/T1/T2/T4 仍分别归换相、
换相间隔、UART1 波特率和 20kHz 主循环使用。

控制台工具：

```bash
python3 tools/debug-uart-console.py /dev/ttyUSB0
```

参数配置命令：

```text
set node 1|2   # 只改当前运行值
save           # 写入 Flash，掉电保留
load           # 从 Flash 重载
defaults       # 恢复编译期默认值，不自动保存
```

固定占空比台架测试命令：

```text
test arm
test run 10 2000
test stop
```

测试上限为 20% 占空比、2000ms。`test arm` 只授权，不直接启动；`test run`
仍要求 AM32 正常解锁，且 `ESC_MOTOR_TEST_ENABLE=1`、nFAULT 正常。到期、
nFAULT、信号失联或 `test stop` 都会执行全关断。默认安全镜像保持
`ESC_MOTOR_TEST_ENABLE=0`，会拒绝电机测试命令；实际台架镜像通过：

```bash
tools/build-bench.sh
APP_HEX=app/Objects/bench/AM32_AI8051U_bench.hex tools/flash-app.sh       # U1/A
APP_HEX=app/Objects/bench/AM32_AI8051U_b_bench.hex tools/flash-app.sh     # U5/B
```

bench 镜像不会上电自动使能功率级，只有合法的 `test run` 在 nFAULT 正常时
才调用运行期开关；停止、超时和故障都会关闭功率级。

需要重新观察 P3.0/P3.1 波形时，临时把 `ESC_DEBUG_UART_ENABLE` 改为 `0`、
把 `ESC_BRINGUP_LED` 改为 `1` 后重建；两种镜像不能混烧使用，默认仓库镜像是
调试串口版。

## 串口不通时的第一件事：跑硬件 UART 自检镜像

软件 UART 一次要串起 TMR3 逐位定时、INT4 起始边沿、`TM3PS`（**扩展
SFR `0x7EFEA3`**，`EAXFR` 没开就被硬件静默丢弃且不报错）、中断优先级、
波特率标定五个变量。只要「主机收不到」，这五个都挨个可疑。

**专用镜像一次性全部绕开**：把 UART1 用 `S1_S = 0b00` 切回**原生 P3.0/P3.1**
（飞控镜像设的是 `0b10` → P1.6/P1.7，波特率发生器仍是 TMR2，同一条公式），
收发全轮询、不开任何中断、不初始化 PWM/ADC/比较器/换相定时器。

SDK 引脚表（`zf_driver_uart.h` 的 `uart_pin_enum`）证实**只有 UART1** 能落在
P3.0/P3.1 上；UART2/3/4 分别在 P1.2/P1.3、P0.0/P0.1、P0.2/P0.3。

```bash
tools/build-uart-bringup.sh
APP_HEX=app/Objects/uartbt/AM32_AI8051U_uartbt.hex   tools/flash-app.sh   # U1
APP_HEX=app/Objects/uartbt/AM32_AI8051U_b_uartbt.hex tools/flash-app.sh   # U5
python3 tools/debug-uart-smoke.py /dev/ttyACM0
```

上电先来一行、之后每秒一行、收到字符回一行：

```text
AM32-AI8051U uart=HW1 pins=P3.0/P3.1 baud=19200
AM32-AI8051U fw=2.21 uart=HW1 P3.0/P3.1
RX a
```

⚠ 该镜像**不能飞、不能解锁、不能转电机**，也收不到 KISS 油门帧
（UART1 已被挪到 P3.0/P3.1，不再是 P1.6/P1.7）。验完换回正常镜像。
`build-uart-bringup.sh` 结束会把源码开关恢复成默认（`ESC_UART_BRINGUP=0`、
`ESC_DEBUG_UART_ENABLE=1`）。

⚠ 这个镜像在 `initAfterJump()` 之后必须自己调 `configSystemClock()`：
它平时是在 `initCorePeripherals()` 里面调的，而 `initAfterJump()` 只设
`IAP_TPS`。不补这一步就等于跳过时钟配置，CPU 停在复位默认内部时钟上，
波特率和 1ms 节拍全是错的。晶振起不来时 `configSystemClock()` 会停住不进
主循环，所以「一个字都没收到」也能顺带说明晶振没振。

## 串口油门

节流唯一来源是控制总线，**收 KISS 协议 FC→ESC 方向 10 字节帧**：
`0x0F` / eRPM×4 / `throttle`(0..255) / `counter` / `throttle^counter` / CRC8。
两颗 MCU 各取各的 eRPM 字节，不抢油门。逐字节定义见设计书 §5b。

⚠ 上游 `Src/kiss_telemetry.c` 是**发送**方向，同样 10 字节但字段完全不同
（没有 `0x0F` 帧头、没有 throttle、没有 counter）。**不要把它当收帧格式用。**

**遥测默认关闭**：TX 是二极管或的，两颗同时驱动不会损坏硬件，但两路信号
会在线上叠加成不可解析的帧。

## Change Rules

- `app/Objects/`、`app/Listings/`、`.hex`、`.map`、`.obj` 不入库。
- 新增 `.c` 必须登记进 `AM32_AI8051U.uvproj` 的 `<Groups>` ——
  文件在磁盘上不等于会被编译。两个 target 的 `<Groups>` 要同步。
- 不改 `docs/ref/**`。
- 每阶段一次 conventional commit，中文，说明「改了什么、为什么」。
- 注释里凡是引用上游或参考工程的，写明出处
  （例：`// 参考 docs/ref/AM32/Src/main.c:2173`）。

## 上板前必读

未在真机验证过的、按可能性排序的坑（详见设计书 §7 和各文件头注释）：

1. **20kHz 中断占用率**。已做静态估算（反汇编 HEX，按指令类别算时钟）：
   - 1T 模式确认开着（`AUXR`/`T4T3M` 的 x12 位全清）
   - 中断进出固定开销 **40–70 时钟**（预算的 2–3.5%）
   - 32 位乘除走 STC 硬件 MDU（单条 `MOV 0xED,#x` + RET），**几乎免费**
   - **平均循环 20–30%**，健康
   - **最坏循环（三路 PID 同开）约 55%–111%**，取决于 1T 内核每指令实际
     时钟数 k（0.6~1.0）—— 这是唯一还没定的量
   - 应对见下
2. **解锁瞬间会停摆 20kHz 循环**。`tenKhzRoutine()` 里有
   `for (i = 0; i < cell_count; i++) { playInputTune(); delayMillis(100); }`，
   而 `playInputTune()` **第一行就是 `__disable_irq()`**，内部 3 次
   `delayMillis(100)`。6S 电池 = 6 次 = 名义 1.8 秒（`delayMicros` 标定后
   实际约 120ms）。期间 UART 收帧全丢、比较器不服务。
   **这是上游 AM32 的原样行为**（`docs/ref/AM32/Src/main.c:1376-1389`），
   按「电机控制逻辑逐字移植」契约**不许改**。若实测飞控因此掉线，
   唯一能动的是 `default_settings[]` 里的 `low_voltage_cut_off`（置 0
   就不走这条路径）或把 `cell_count` 判据改掉 —— 但后者是逻辑改动。
   ⚠ 上一版 `VOLTAGE_DIVIDER` 填 802 时 `cell_count` 会变成 68，停摆
   20 秒以上。修成 80 之后才是 6。
3. **加大 `PID_LOOP_DIVIDER` 对最坏情况无效**（原先这里写错了）。
   `PID_LOOP_DIVIDER` 只让 PID **跑得少一点**，但跑的那一次成本一分不变。
   而峰值超标恰恰就发生在那一次。**它只降低平均值。**
   真要压峰值，按可行性排序：
   - 参数层面关掉不用的 PID 环（限流 / 防堵转 / 转速环），每关一路省 ~330
     周期。**不动代码，首选**
   - 降 `LOOP_FREQUENCY_HZ`（20k→10k），窗口翻倍
   - **先实测**：在 `tenKhzRoutine()` 入口/出口翻转一个空闲 GPIO，示波器量
     脉宽，一个数就能把 k 定死。答案在 55% 和 111% 之间全靠猜没意义
4. **BEMF 虚拟中点**。上电第一件事量 P4.5 上的电压，确认它等于
   三相分压电压的平均值。
5. **串口一帧都收不到**。看 `esc_serial_frames_ok` 涨不涨、
   `esc_serial_resyncs` 是否暴涨。
6. **`nFAULT` 上电即低** → 锁死且不自动重启（这是设计意图）。
7. **`delayMicros` 系数是估算值**（`DELAY_MICROS_PER_TICK=3`），需示波器
   标定才能满足 <5% 精度。它决定上面第 2 条是 120ms 还是 1.8 秒（差 15 倍）。

### 信号失联后会「永久挂死」（2026-10-03 修正）

`NVIC_SystemReset()` 原是 ARM 残留的 `while (1)`（STC 没有 NVIC，参考工程
Icey 那边也是这句）。上游在信号超时/失步时调它,语义是「复位重新握手」,
但 `while (1)` 把它变成**永久挂死**:20kHz 中断还在跑,电机虽已被 `allOff()`
关断,**调试口从此不再有任何输出**。台架无飞控帧时 `signaltimeout` 必涨到
判据,于是串口「说两秒然后彻底安静」,极易误判成串口坏了。

现改为 STC 真正的软件复位 `IAP_CONTR = 0x20`(SWRST=1,SWBS=0 —— SWBS 必须
为 0,否则复位进 ISP 下载模式,串口只剩 BSL 握手没有固件输出)。

⚠ 台架验证判据:烧默认镜像,**持续听 30s**。若反复听到周期性 `AM32 debug UART
ready` + `AM32-AI8051U node=..` 信标(周期 ≈2.3s),说明信号超时在触发软件复位
——这是**上游设计的行为**,不是 bug,只是现在能看见了。接上飞控发 KISS 帧后
不再触发。
