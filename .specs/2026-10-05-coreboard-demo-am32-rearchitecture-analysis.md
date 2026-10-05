# Spec Contract: Coreboard Demo AM32 Re-architecture Analysis

- **Created**: 2026-10-05
- **Status**: Completed (analysis; implementation not approved)
- **Target Files/Modules**: `app/`, `AM32_AI8051U.uvproj`, `tools/`, `/home/Sighthesia/0_Files/Producing/Hardware/MCU/STC32/STCAI8051U_Library/Example/Coreboard_Demo`

## 1. Core Objective

评估是否可以把当前不稳定且复杂的 AI8051U AM32 电调工程，改为复用
`Coreboard_Demo` 的稳定启动与外设框架，同时只移植 AM32 的电调核心 APP
驱动逻辑；输出可执行的迁移边界、风险、阶段计划和验收方法。

## 2. Hard Constraints & Negative Rules

- [x] **C-01**: 本阶段以分析和架构建议为主，不未经确认改写换相、启动、PID、保护或控制判据。
- [x] **C-02**: 必须对照真实 `Coreboard_Demo` 源码、工程配置和 SDK 版本，不能只按文件名推断。
- [x] **C-03**: 必须区分“可以复用的稳定例程外壳”和“必须保留/重写的 AM32 电机控制核心”。
- [x] **C-04**: 分析必须覆盖 AI8051U 的时钟、PWM、ADC/比较器、定时器、UART、GPIO、内存模型、C251 工具链和中断向量。
- [x] **C-05**: 任何建议都要说明对双 MCU、双路电调、P1.6/P1.7 控制总线及安全关断的影响。
- [x] **C-06**: 未确认的硬件事实、时序或参考工程行为必须标为假设，并给出实测/反汇编/构建验证方法。

## 3. Atomized Acceptance Criteria

- [x] **AC-01**: 列出现有工程启动链和核心外设依赖，指出导致不稳定/复杂的主要耦合点。
- [x] **AC-02**: 列出 `Coreboard_Demo` 的初始化顺序、时钟来源、外设配置、ISR 组织、串口实现和工程构建边界。
- [x] **AC-03**: 建立逐模块复用矩阵：直接复用、适配后复用、必须重写、禁止复用。
- [x] **AC-04**: 明确 AM32 核心 APP 与底层 HAL 的最小接口契约，至少覆盖 PWM/换相、采样、时间基准、输入、故障和关断。
- [x] **AC-05**: 评估迁移后是否仍能满足 20kHz 主循环、换相定时、零交叉捕获、C251 C89、IRAM/程序空间和向量限制。
- [x] **AC-06**: 给出推荐架构，至少包含分阶段迁移路径、每阶段可独立烧录/回退的诊断镜像和验收判据。
- [x] **AC-07**: 明确哪些现有调试控制台、运行期配置、bench test 和诊断代码应暂缓移植，以降低首轮风险。
- [x] **AC-08**: 给出结论：可行、条件可行或不建议，并列出需要用户确认或上板验证的阻塞项。

## 4. Edge Cases & Boundary Conditions

- `Coreboard_Demo` 可能针对不同封装、不同晶振或不同 UART 引脚，不能直接复制寄存器值。
- 稳定例程可能使用轮询而不是中断；轮询结构若占用主循环时间，不能直接承载 AM32 的实时换相链。
- 比较器零交叉和 PWMA 互补输出可能不在 Coreboard Demo 中，必须单独验证硬件语义。
- C251 的 `int`、内存模型、绝对地址 XDATA 和中断向量布局可能与 Demo 工程不同。
- 两颗 MCU 必须使用同一套代码但保持节点地址、故障隔离和控制总线行为正确。
- 迁移期间不能让默认镜像意外打开功率级或主动遥测。

## 5. Audit Findings

### 5.1 结论

结论为 **条件可行，但不建议直接用 `Coreboard_Demo` 重建电调底层**。
推荐“保留当前已验证的专用硬件层，借鉴 Demo 的线性启动、回调边界和验证方法，
先移出诊断/配置复杂性，再逐步收紧 AM32 APP-HAL 接口”。

关键事实：当前 `app/AM32_AI8051U.uvproj` 没有编译任何 Seekfree SDK 的 `.c` 文件；
SDK 目前只是头文件、宏和参考资料，当前固件的时钟、GPIO、PWM、ADC、UART 和 ISR
均由 `app/Mcu/8051u/` 自己实现。因此“换成 Demo 外壳”会引入新依赖，而不是复用
当前正在工作的稳定代码。

### 5.2 可复用矩阵

| 模块 | 判定 | 处理建议 |
| --- | --- | --- |
| `Coreboard_Demo` 的 `main/isr` 组织方式 | 适配后复用 | 采用线性初始化、ISR 只采样/置标志、主循环处理非实时事务；ISR 回调改为直接调用 |
| `zf_common_interrupt.c` 优先级映射 | 直接复用其思路 | 可作为 IP/IP2/IP3 位映射的交叉校验，不引入 SDK 函数指针热路径 |
| `zf_driver_gpio.c` | 禁止直接复用 | 本板还需要施密特、数字输入、P1SR/P1DR，SDK GPIO API 表达不了 |
| `zf_common_clock.c::clock_init()` | 禁止直接复用 | 会清 P3 模式、把 UART1 切回 P3.0/P3.1，并提前开 EA；可能误开 DRV8320 |
| `zf_driver_pwm.c` | 禁止直接复用 | 不配置死区/OSSI/CCPC/COMG，无法表达浮空相，且使用浮点 |
| `zf_driver_adc.c` | 禁止直接复用 | 轮询单通道；本板需要 PWMA-TRGO 双通道轮换和 ADC ISR |
| `zf_driver_pit.c` | 仅 TMR4 算法可参考 | TMR0/TMR1 模式、自动开中断和自由运行语义均与电调不符 |
| `zf_driver_uart.c` | 仅引脚/波特率枚举可参考 | DMA 单字节接收、无 TX 中断、无 REN 回环窗口，不可直接替换控制总线层 |
| SDK 全量 `printf/fifo/debug` | 暂缓 | 会增加 CODE/IRAM 和启动路径，不属于首轮电机核心 |
| AM32 `app/Src` 控制核心 | 保留 | 换相、PID、保护、启动判据保持原样，仅通过最小 HAL 契约调用硬件层 |

### 5.3 主要风险与验证

- 当前最大结构风险是 `main()` 同时承担正常启动、UART bring-up、soft-test 和 LED
  bring-up 四种语义；默认镜像应恢复为单一路径，诊断镜像独立构建。
- `ADC_raw_volts`、`ADC_raw_current` 等跨 ISR 共享变量缺少完整 `volatile` 契约，需先
  做反汇编和增量修正，不能把它归因于 SDK。
- `tenKhzRoutine()` 的真实最坏占用仍需示波器测量；`LOOP_FREQUENCY_HZ=20000`、TMR0/
  TMR1/TMR4 的 1us 时基和 CMP/TMR0 优先级必须保持。
- 已确认的 UART 二极管方向问题是硬件拓扑问题；软件重构不能替代 CTRL_TX 总线侧波形
  验证。正常镜像 `ping` 无响应的剩余原因尚未由本次只读审计单独证明。
- 双 MCU 必须保留两个 target 的节点头文件、P1.6/P1.7 共享 RX、二极管隔离 TX、默认
  遥测关闭和 P3.5/nFAULT 硬关断。

### 5.4 推荐迁移路径

1. **稳定化当前工程**：去掉默认镜像中的控制台、启动轨迹、运行期 Flash 配置、bench
   和多条诊断岔路；保留单一启动链和最小 KISS 接收路径。
2. **建立 `board_safe_init` 边界**：把安全关断、40MHz 晶振故障闸门、GPIO、PWMA、CMP、
   ADC、UART、TMR0/TMR1/TMR4 初始化按 Demo 的线性风格拆开，但不替换已验证寄存器语义。
3. **冻结 `am32_app` 接口**：以现有 `phaseouts.h`、`commutate.h`、`peripherals.h`、
   `adc.h`、`uart.h` 的最小契约为边界；控制逻辑逐字保留。
4. **独立诊断 target**：需要 LED、控制台、bench 或 UART 原始回环时单独编译/烧录，
   默认固件不携带这些路径。
5. **逐层验收**：空壳时钟/GPIO → PWM/死区 → ADC 标度 → CMP 零交叉 → TMR0 换相 →
   20kHz 占用 → 单 MCU KISS → 双 MCU 总线 → bench，任何阶段失败都可回退上一个镜像。

## 6. Execution & Verification Log

- [x] Initial repository and reference-example inspection
- [x] Cross-module compatibility matrix
- [x] Architecture recommendation and migration stages
- [x] Build/toolchain and hardware verification plan
- [x] Final contract audit
