# Seekfree AI8051U 双路电调 AM32 移植设计

- **日期**：2026-10-06
- **状态**：已确认，实施中；物理验证待上板
- **关联契约**：`.specs/2026-10-06-seekfree-am32-dual-esc-port.md`
- **硬件依据**：`docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel`
- **参考工程**：`docs/ref/AI8051U_BLDC_Project/SEEKFREE_AI8051U_BLDC`
- **控制核心参考**：`docs/ref/AM32` 2.21
- **AI8051U 参考移植**：`docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18`

## 1. 目标和范围

本设计将指定的 Seekfree AI8051U BLDC 工程作为 C251 工程和 SDK 基础，把 AM32 2.21
的电机控制核心移植到五寸六旋翼双路 BLDC 电调板。板上 U1 和 U5 各自运行一份相同的
固件，各驱动一路三相桥，二者通过 CN3 共用飞控控制总线。

本次交付包含：

- 可由 Keil C251 构建的 AI8051U 双目标工程。
- 依据网表实现的时钟、GPIO、互补 PWM、硬件死区、比较器、ADC、定时器和 UART HAL。
- AM32 2.21 的换相、启动、无感闭环、PID、限压限流、方向和失效保护逻辑。
- UART1/P1.6-P1.7 上的广播油门接收和按节点地址的 ASCII 命令应答。
- U1/节点 1 与 U5/节点 2 的独立目标配置、构建脚本和静态验证。

本次不包含：

- bootloader、运行期参数 EEPROM、AM32 DShot/DroneCAN 输入路径。
- 默认生产镜像中的主动日志、主动遥测和无寻址双节点应答。
- 直接复用 Seekfree 示例的 BLDC 控制算法作为最终控制核心。

## 2. 设计原则

### 2.1 分离控制核心和硬件层

AM32 `app/Src` 只依赖稳定的电调 HAL 契约，不直接操作 AI8051U SFR。所有允许因 MCU
不同而改变的内容集中在 `app/Mcu/8051u/`：寄存器、引脚、定时器、PWM 换相、ADC 采样、
比较器零交叉、串口收发和中断入口。

AM32 控制逻辑保持上游行为。允许的差异仅限于：

- AI8051U 寄存器和位操作。
- AI8051U HAL 函数名和中断入口。
- C251 类型宽度、C89 语法和存储区修正。
- 由内部 IRC48M（默认；晶振板为 40MHz 外部晶振）重新计算的时间基准。
- 没有本板硬件的输入、温度和 bootloader 分支被关闭或删除。

任何控制律、换相方向、启动判据、PID 增益、状态机顺序或保护阈值的改变都不属于本设计。

### 2.2 参考工程的使用边界

Seekfree 工程用于提供：

- C251 工程 XML、内存模型和启动文件集成方式。
- AI8051U SDK 的厂商头、时钟和基础类型定义。
- 可验证的 C251 include path、library path 和文件分组格式。
- 时钟、GPIO、ADC、PWM、UART 示例的寄存器来源和初始化顺序参考。

Seekfree 示例中的 `bldc/motor_control.c`、轮询输入和通用 PWM/ADC 驱动不直接作为最终
电调运行时实现。电调需要换相 COM 事件、硬件死区、比较器中断和高频 ADC 采样，这些
语义由专用 HAL 明确实现。

### 2.3 双 MCU 总线原则

两颗 MCU 的 RX 并联，因此广播接收是默认行为。两颗 MCU 的 TX 经 BAT54 二极管或到同一
根总线，任何未约束的同时发送都会造成数据叠加。因此：

- 油门帧只接收，默认不回传。
- `@1`/`@2` 只允许被点名节点执行并应答。
- `@0`/`@*` 是广播执行，不产生应答。
- 生产镜像不主动发送启动日志、报告或遥测。
- 诊断镜像若启用发送，也必须沿用同一寻址规则。

## 3. 工程结构

```text
app/
  Inc/
    common.h              AM32 公共运行状态
    functions.h           数学、CRC、延时接口
    signal.h              输入和失联状态接口
    sounds.h              启动音接口
    eeprom.h              编译期默认参数接口
    kiss_telemetry.h      AM32 遥测类型和 CRC 复用接口
    targets.h             本板硬件常量和编译开关
    main.h                电调 HAL 公共入口
    esc_serial.h          9 字节油门帧和 ASCII 命令接口
  Src/
    main.c                AM32 主状态机及启动链适配
    functions.c           AM32 数学、CRC、延时适配
    signal.c              AM32 输入判定和失联保护适配
    sounds.c              AM32 声音/启动反馈适配
    eeprom.c              编译期默认参数桩
    firmwareversion.c     固件版本
    esc_serial.c          广播油门帧和地址命令解析
  Mcu/8051u/
    Inc/
      mcu.h               AI8051U SFR、定时器、PWM 类型和原子访问
      peripherals.h       AM32 外设宏契约
      phaseouts.h         六步换相输出契约
      commutate.h         比较器零交叉和换相接口
      adc.h               ADC 采样接口
      uart.h              UART1 收发接口
      stc8051u_it.h       ISR 声明和共享状态
     Src/
       board_init.c        板级初始化编排
       board_clock.c       时钟和启动故障路径
       board_gpio.c        GPIO 与 UART 引脚模式
       board_compare.c    比较器输入和初始化
       board_pwm.c        PWMA 初始化和 PWM 访问器
       board_timers.c     TMR0/TMR1/TMR4 与定时器关断
       board_protection.c ENABLE/nFAULT、看门狗和复位
       phaseouts.c         PWM 状态和安全关断
       adc.c               ADC14/ADC0 采样和中断数据
       uart.c              UART1/P1.6/P1.7 环形收发
       stc8051u_it.c       5 个运行期中断入口
    Lib/
      AI8051U_32_MDU32.LIB
  target/
    A/esc_node.h          U1，节点 1
    B/esc_node.h          U5，节点 2
  libraries/              从指定 Seekfree 工程裁剪并 vendored 的 SDK
  AM32_AI8051U.uvproj
```

新增的每一个 `.c` 必须在 `AM32_AI8051U.uvproj` 的两个 target 的 `<Groups>` 中登记。SDK
文件保持参考工程的许可证和版权说明，未经需要不修改 vendored 内容。

## 4. 硬件映射和 HAL 契约

### 4.1 时钟和安全启动

启动顺序固定为：

1. 复位后保持 PWMA 关闭、P3.5 ENABLE 输出低电平。
2. 打开扩展 SFR 访问并配置默认内部 IRC48M（晶振板编译期切换外部 40MHz）。
3. 验证时钟源稳定；失败时不换源，保持功率级禁止并进入故障状态。
4. 配置 GPIO、PWMA、ADC、UART1、TMR0/TMR1/TMR4 和比较器。
5. 清空换相状态、采样状态和串口状态。
6. nFAULT 只做运行期瞬时保护（读低即关断+解 armed，回高自恢复），不门控启动链、不锁死、不停机。
7. 最后开启中断。

晶振板编译期 opt-in 路径使用 `XOSCCR=0xC0`、`CLKDIV=0`、`CLKSEL=0x01` 的 40MHz
配置。运行期不允许在 40MHz 与 IRC48M 之间切换，因为 PWM ARR、换相时间、延时和
波特率均按编译期时钟计算。

### 4.2 引脚和外设

| 功能 | AI8051U 资源 | HAL 约束 |
| --- | --- | --- |
| 三相互补 PWM | P0.0-P0.5，PWMA 三对 | `PWMA_PS=0x55`，硬件插入死区 |
| 相 A BEMF | P4.6 | 比较器正端选择 A |
| 相 B BEMF | P5.1 | 比较器正端选择 B |
| 相 C BEMF | P5.0 | 比较器正端选择 C |
| BEMF 中点 | P4.5/P4.4 共用通路 | 比较器负端选择 CMPNS=0 |
| 比较器输出 | P4.1/LED1 | 高电平点亮，不能当普通心跳语义使用 |
| 电流采样 | P0.6/ADC14 | 5V ADC 基准，更新 `ADC_raw_current` |
| 母线采样 | P1.0/ADC0 | 5V ADC 基准，更新 `ADC_raw_volts` |
| 驱动使能 | P3.5 | 低电平关断，故障路径强制拉低 |
| 驱动故障 | P3.3 | 低有效，瞬时保护（关断+解 armed，回高自恢复），不锁存不停机 |
| 控制总线 RX | UART1/P1.6 | 高阻输入，关闭上下拉 |
| 控制总线 TX | UART1/P1.7 | 高速强推挽输出；BAT54 阴极接 P1.7，阳极接 CTRL_TX |
| ISP | P3.0/P3.1 | 固件不配置为应用调试 UART |

目标常量使用（默认内部 IRC48M；晶振板重编译 `ESC_CLOCK_SOURCE =
ESC_CLOCK_CRYSTAL` 时为 40UL）：

```c
#define CPU_FREQUENCY_MHZ  48UL
#define ADC_MILLIVOLT_REF  5000UL
#define VOLTAGE_DIVIDER    80U
#define MILLIVOLT_PER_AMP  50U
#define BAUD_RATE          115200UL
#define LOOP_FREQUENCY_HZ  20000UL
```

`VOLTAGE_DIVIDER=80` 表示 AM32 标度中使用的“分压比乘 10”值，不能替换为物理比值
802 或未经量纲换算的 8.02。所有乘法和除法在 C251 下显式提升到 32 位。

### 4.3 PWM、换相和故障

`phaseouts.c` 提供以下最小接口：

```c
void allOff(void);
void fullBrake(void);
void allpwm(uint16_t duty);
void twoChannelForward(uint16_t duty);
void twoChannelReverse(uint16_t duty);
void proportionalBrake(uint16_t duty);
void comStep(int step);
```

输出状态切换先禁止不应导通的相位，再写入新的 CCER/比较值；CCPC 预装载打开时，
换相完成必须发 `PWMA->EGR = 0x20` 的 COM 事件。`generatePwmTimerEvent()` 使用的
UG 事件 `0x01` 只用于普通更新，不能代替 COM 事件。

`allOff()` 是所有失效路径的统一关断入口：关闭 PWM 输出、清除换相使能并拉低 ENABLE。
nFAULT 低电平时 20kHz 环路瞬时关断并解除 armed，引脚回高后自动恢复；
不锁存、不停机；使能瞬间仍要求引脚为高。

### 4.4 比较器和零交叉

`commutate.c` 提供：

```c
void maskPhaseInterrupts(void);
void changeCompInput(uint8_t phase);
void enableCompInterrupts(void);
uint8_t getCompOutputLevel(void);
void zcfoundroutine(void);
uint8_t getBemfState(void);
```

比较器自身中断使用向量 21，比较器正端随当前浮空相切换，负端保持合成中点通路。
P4 口中断配置可保留为回退注释，但不作为默认零交叉中断源。

### 4.5 ADC 和时间基准

ADC 中断只负责读取当前转换结果并更新 `volatile uint16_t ADC_raw_current` 和
`volatile uint16_t ADC_raw_volts`。采样配置使用 PWMA 触发或等效的固定相位采样，不能
把两个通道变成主循环轮询。

TMR0 用于换相间隔，TMR1 保留给与 AM32 对齐的换相链辅助时间基准，TMR4 产生 20kHz
主循环。所有时间常量按 40MHz 重新计算，换相时间的 LSB 统一定义并在构建/上板文档
中记录，不能直接复制 170MHz 目标的常量。

## 5. AM32 核心适配

### 5.1 必须保持的函数

以下函数按 AM32 2.21 逐函数对照移植，不改变算法和状态机：

- `doPidCalculations`
- `getSmoothedCurrent`
- `getBemfState`
- `commutate`
- `PeriodElapsedCallback`
- `interruptRoutine`
- `startMotor`
- `setInput`
- `tenKhzRoutine`
- `processDshot` 的必要公共状态逻辑，去除实际 DShot 输入依赖
- `advanceincrement`
- `zcfoundroutine`
- `map`
- `getAbsDif`
- `get_crc8`
- `update_crc8`

上游函数体中每一处 STC 差异都使用简短注释说明原因，并标注参考工程路径和行号。

### 5.2 删除或关闭的路径

- `dshot.c` 的硬件输入路径不加入工程；油门唯一来源是 `esc_serial.c`。
- DroneCAN、CRSF、PWM/PPM 输入、bootloader 检测和 devinfo 页不加入工程。
- 无 NTC 硬件，温度读取走关闭分支，限温参数使用关闭值。
- 参数读取只从编译期默认值初始化，不执行运行期 Flash 擦写。
- 默认遥测关闭，避免双节点主动发送。

### 5.3 串口输入注入点

合法广播油门帧经过 `escSerialPoll()` 后，只更新本节点的输入变量：

```c
newinput = (uint16_t)(1000UL +
                      ((uint32_t)throttle * 1000UL) / 255UL);
signaltimeout = 0;
```

`newinput` 保持 AM32 `setInput()` 的 1000..2000 微秒语义。非法帧不修改 `newinput`，
也不清除 `signaltimeout`，让原有失联保护继续生效。

## 6. 串口协议

### 6.1 UART 参数和接收边界

- UART1，115200 8N1，重映射到 P1.6/P1.7。
- RX 中断只读取 SBUF、清除 RI 并写入固定大小环形缓冲。
- 主循环负责帧解析、CRC、节点槽位选择、ASCII 命令和 AM32 输入更新。
- TX 采用有限长度非阻塞环；发送前清 TI，再写 SBUF；发送完成后按边界恢复接收。
- TX 突发期间可短暂关闭 REN 处理本机回环，但不能长期关闭 REN。
- 缓冲溢出丢弃当前帧并重新寻找 `0x0F` 或 ASCII 行起点。

### 6.2 9 字节油门广播帧

| 偏移 | 长度 | 字段 | 处理 |
| ---: | ---: | --- | --- |
| 0 | 1 | `0x0F` | 固定帧头 |
| 1..4 | 4 | `erpm[0..3]` | 4 个电机槽位，各节点取自己的槽位 |
| 5 | 1 | `throttle` | 0..255，映射到 1000..2000 |
| 6 | 1 | `counter` | 帧序号，按协议检查重复/乱序 |
| 7 | 1 | `throttle ^ counter` | 字段校验 |
| 8 | 1 | CRC8 | X.Over CRC8，覆盖偏移 0..7 |

帧总长度固定为 9 字节。设计书及旧记录中的“10 字节”是笔误，不作为实现依据。

帧校验成功、序号相对本节点上一次已接受帧有效且本节点槽位存在时：

1. 读取 `erpm[ESC_NODE_ADDRESS - 1]` 对应槽位。
2. 将 throttle 注入 AM32 `newinput` 语义。
3. 清零 `signaltimeout`。
4. 更新接收计数和最后帧序号。

帧头、长度、异或校验、CRC、槽位或序号检查失败时，丢弃整帧，不更新电机输入，也不
推进“上一次已接受帧”的序号状态。每个节点分别维护自己的接收序号状态。

### 6.3 ASCII 地址命令

ASCII 命令按完整文本识别，不依赖 `\r` 或 `\n` 结束，格式如下：

```text
@<address> <command> [arguments]
```

解析器在收到完整的已知命令后立即执行，因此命令可以连续发送，例如
`@1 ping@1 status`。`\r` 和 `\n` 仅作为兼容旧终端的忽略字符；它们不会触发命令。
如果它们出现在未完成的命令候选中，则丢弃该候选。没有 `@` 前缀的广播命令同样不需要换行结束。

地址语义：

| 地址 | 执行节点 | 是否应答 |
| --- | --- | --- |
| `1` | 节点 1 | 节点 1 应答 |
| `2` | 节点 2 | 节点 2 应答 |
| `0` | 两个节点 | 不应答 |
| `*` | 两个节点 | 不应答 |

首轮最小命令集：

| 命令 | 作用 | 应答示例 |
| --- | --- | --- |
| `ping` | 验证双向 UART 和节点身份 | `PONG node=1 fw=2.21` |
| `status` | 返回运行、故障、电压、输入和计数 | `STATUS node=1 ...` |
| `report` | 返回启动和硬件自检摘要 | `REPORT node=1 ...` |
| `stop` | 清除输入并执行安全关断 | `OK node=1 stop` |
| `?` | 返回命令帮助 | `HELP node=1 ...` |

没有 `@` 前缀的 ASCII 行按 `@*` 广播处理：两节点都可执行允许广播的命令，但都不应答。
解析器必须优先识别地址前缀，不能让另一颗 MCU 因“写给别人”而发送 `ERR`。生产镜像
只接入不会绕过 AM32 安全判据的命令；停止/关断命令始终允许广播。

### 6.4 协议状态和安全规则

`esc_serial.c` 维护：

```c
void escSerialInit(void);
void escSerialPoll(void);
void escSerialOnRxByte(uint8_t byte);
uint8_t escSerialTakeThrottle(uint16_t *input_us);
uint8_t escSerialCommandIsForNode(uint8_t address);
void escSerialReply(const char *text);
```

`escSerialReply()` 只能由寻址命令路径调用。广播油门帧永远不触发应答。串口收到坏帧、
半帧或未寻址命令时，不得改变 `armed`、`running`、`newinput` 或故障锁定状态。

## 7. 构建目标和文件配置

工程保留两个 target：

| Target | 节点头文件 | 节点地址 | 输出名 |
| --- | --- | ---: | --- |
| `AM32` | `app/target/A/esc_node.h` | 1 | `AM32_AI8051U.hex` |
| `AM32_B` | `app/target/B/esc_node.h` | 2 | `AM32_AI8051U_b.hex` |

两个 target 的 C251 设置保持一致：

- `MemoryModel=3`
- `Optim=7`
- `INTVECTOR(0x0000)`
- `CLOCK=40000000`
- `IRAM(0-0x7FF)`、`XRAM(0x10000-0x17FFF)`、`IROM(0xFF0000-0xFFFFFF)`

节点差异通过 include path 首项选择，不使用 C251 不支持的 `-D` 命令行宏。复制 XML
target 块时使用换行锚点 `\n    </Target>\n`，避免误命中 `<TargetOption>` 内部嵌套的
同名选择器。

## 8. 实施阶段和提交边界

### 阶段 1：工程骨架

恢复 `app/`、SDK 最小文件集、C251 启动文件、两个 target 和空安全 `main`。验收为两个
target 都能链接并生成 hex；不初始化功率级。

### 阶段 2：安全硬件 HAL

加入时钟、GPIO、ENABLE/nFAULT、PWMA、硬件死区和 `allOff()`。验收为复位和故障时功率
级保持关闭，PWM/死区寄存器配置可由静态检查确认。

### 阶段 3：实时外设

加入 ADC14/ADC0、TMR0/TMR1/TMR4、比较器和 5 个 ISR。验收为向量号、优先级、寄存器组、
共享 `volatile` 状态和 TMR4 20kHz 逻辑通过静态检查。

### 阶段 4：AM32 核心

逐文件移植 AM32 公共头和核心源，建立 HAL 适配点。验收为 AM32 函数级对照表完成，
没有把 Seekfree BLDC 算法混入最终控制链。

### 阶段 5：串口广播和寻址应答

加入 9 字节油门收帧、CRC、节点槽位选择、ASCII 命令和应答抑制。验收为单节点和双节点
静态协议测试通过，广播命令不产生双节点应答。

### 阶段 6：双目标交付和上板验证

完善 build/verify/flash 辅助脚本、函数对照表、协议文档和上板验证步骤。验收为两个目标
都达到 C251 `0 Error(s)`，生产路径默认不主动发送，构建产物不入库。

每个阶段单独使用 conventional commit。代码中的参考工程注释必须包含实际仓库路径，
例如：

```c
/* 参考 docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Src/phaseouts.c。
 * 本处仅复用 AI8051U PWMA 寄存器布局，控制状态仍来自 AM32 2.21。 */
```

## 9. 验证门禁

### 静态验证

- 检查每个工程 `<Groups>` 中登记的 `.c` 与磁盘文件一致。
- 检查两个 target 的节点地址、输出名和 include path 一致性。
- 检查 PWM、ADC、比较器、UART 引脚与网表映射。
- 检查 ISR 向量只使用 1、4、5、20、21，且没有未声明的高向量入口。
- 检查 ISR 与主循环共享变量的 `volatile` 修饰和读写宽度。
- 检查生产配置没有主动 UART、遥测、bench 或运行期参数路径。
- 检查所有宽度敏感常量带 `UL` 或显式 32 位转换。

### 构建验证

```bash
tools/build-app.sh
python3 tools/verify-image-profile.py
python3 tools/verify-isr-shared-state.py
python3 tools/verify-esc-build-contract.py
```

Keil C251 两个 target 必须达到 `0 Error(s)` 并生成对应 hex。编译期 `warning C` 必须
逐条处理；链接器未调用段等非致命告警单独记录，不能掩盖 C251 类型或语法问题。

### 上板验证

1. 单片验证 IRC48M 时钟、ENABLE 低电平和 nFAULT 瞬时保护（拉低确认关断，回高确认恢复）。
2. 示波器验证 P0.0-P0.5 互补 PWM、死区和 COM 换相更新。
3. 量测 P4.5 合成中点和三相 BEMF，确认比较器零交叉方向。
4. 验证 ADC 母线、电流标度和低压/限流行为。
5. 单节点发送 9 字节油门帧，确认输入和失联超时。
6. 双节点同时接收广播帧，确认各自取槽位且默认不发送。
7. 分别发送 `@1 ping`、`@2 ping`、`@0 stop`，确认只有被点名节点应答。
8. 量测 UART TX 在空闲时为高、发送边界不发生两路叠加。
9. 量测 20kHz ISR 占用和换相链延迟，确认主循环不被饿死。

## 10. 未解决但不阻塞书面设计的问题

- 20kHz 最坏执行时间需要上板示波器确认，设计阶段只冻结 ISR 边界和测量方法。
- `delayMicros()` 的 C251 系数需要根据 40MHz 实测标定，不能由参考工程的 35MHz 值直接推断。
- 比较器 P4.4/P4.5 共用通路以已验证参考板和网表为依据，首块板仍需量测确认。
- 串口 TX 回环抑制的具体 REN 恢复窗口在 UART HAL 阶段通过示波器确认，但不能改变
  “广播接收、按地址应答、广播不应答”的协议契约。
