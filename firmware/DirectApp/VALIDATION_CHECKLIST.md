# AI8051U Direct App 验证清单（中文）

## A. 单路限流、无桨验证（先做这一路，禁止装桨）

前置：限流电源，建议 12V/0.5A；电机不接或电机空载但无桨；示波器/万用表。

- [ ] 烧录 HEX 首地址为 0；STC-ISP IRC 频率设 40 MHz；EEPROM 区覆盖 0xFFF800。
- [ ] 上电后 P3.5 (ENABLE) = 0 V；P0.0-P0.5 = 0 V。
- [ ] P4.1 LED1 为 2 Hz 心跳灯（每 250 ms 翻转）；量 10 个周期 ≈ 5.0 s 可粗验 40 MHz（B2，见 README §5.6）。
- [ ] B1 判定实验（独立一次烧写，见 README §6 B1）：烧 `DIRECT_APP_B1_PROBE=1` 构建。
      **接上电机**（R5 这一路），MCU 供电即可，母线可以不加电。上电应先看到 3 次快闪；
      静止时 LED 为每秒一次 60 ms 短亮；用手（或电钻）快速连续转动电机，LED 应变为**常亮**，
      停手后约 0.5 s 退回每秒短亮。判据：**静止安静 + 转动常亮** = B1 通过；
      静止就常亮 = 该输入悬空拾噪；怎么转都不亮 = 三个 CMP+ 都看不到反电动势。
      手转太慢判不出来时换电钻。探针里 `CHYS = 00`（0 mV 迟滞）；若噪声大改成
      `CHYS = 01`（10 mV 迟滞）。
- [ ] map 静态核对（不接板即可做）：默认构建的 `Listings/AI8051U_DirectApp.map` **不得**出现
      `?PR?IV?41`，也不应出现 `?PR?IV?21`；`python3 tools/verify_direct_app.py` 应 0 failure。
- [ ] B1 关闭构建（`DIRECT_APP_B1_COMPARATOR_CLOSED=1`）map 核对：应出现 `FF00ABH ?PR?IV?21`
      与 `?PR?CMP_ISR?_?STC8051U_IT`，仍**不得**出现 `?PR?IV?41`；烧录后 P4.1 仍是 2 Hz 心跳灯
      （`CMPOE=0`，见 README §4.1.2）。
- [ ] 当前 Direct App 默认关闭 UART/ADC DMA：本阶段不应期待 UART 诊断帧或 ADC 读数。
- [ ] 仅在 Keil map 与 DMA 地址映射确认、代码路径经审查后，恢复 DMA 并单独验证 UART。
- [ ] DMA 恢复后再校准 VBUS 分压（`TARGET_VOLTAGE_DIVIDER`）和电流零点（`CURRENT_OFFSET`）。
- [ ] P3.3 (nFAULT) 在 5V 供电下为高。
- [ ] 时钟实测：确认 `CPU_FREQUENCY_MHZ=40` 与实际主频一致（B2）。

## B. 双路验证（两路分别通过 A 后）

- [ ] 两块 MCU 各自独立控制一颗 DRV8320H；CN3 共线 TX/RX 二极管 OR，避免同时发送。
- [ ] 每路单独上电验证，再双路同时上电；检查电源/电流。
- [ ] 无感换相仍被 B1 阻塞（**待判定**）：判定前不得运行电机。判定实验见 README §6 B1：
      `DIRECT_APP_B1_PROBE=1` 构建 → 断电桥、把 `CMPRES` 镜像到 LED1 → 断开电机，用 10k 把
      5V 接到 A 相焊盘，LED 稳定亮 = `CMP-` 看到了虚拟中性点（B1 可关闭）；LED 无反应 =
      B1 成立（需改板/换封装）。判定通过后按 README §6 B1 的步骤关闭 B1：比较器过零路径
      （比较器自身向量 21）已实现，但**过零时序必须先按 C 节标定**，再谈运行电机。
- [ ] 仅在 B1-B5 全部解决并上机实测通过后，逐个置 `DIRECT_APP_Bx_*_CLOSED=1` 与 `DIRECT_APP_MOTOR_ENABLE_ACK=1`。

## 明确未验证

DShot、PWM 油门捕获、CN3 配置协议、过流/过压/温度保护、有感/无感闭环、可飞；
比较器过零时序（`CMPCR2` 滤波延迟、`CMPIF` 置位时机、中断响应延迟）——见下面 C 节，
未完成前不得声明“过零已工作”。

## C. 比较器过零时序标定（仅在 B1 判定通过、置 `DIRECT_APP_B1_COMPARATOR_CLOSED=1` 后；全部未验证）

前置：示波器（≥2 通道）、限流电源；先做不接电机的静态台架，再做低速/低占空比运行。

- [ ] 构建与 map：`DIRECT_APP_B1_COMPARATOR_CLOSED=1` 构建 `0 Error(s)`；map 有
      `FF00ABH ?PR?IV?21` 与 `?PR?CMP_ISR?_?STC8051U_IT`，且**不得**出现 `?PR?IV?41`
      （README §4.1.2 的实测表即此检查）。
- [ ] 静态核对：P4.1 仍为 2 Hz 心跳灯（`CMPOE=0`）；示波器确认比较器输出没有驱动 P4.1。
- [ ] 标定构建：在 `CMP_IRQHandler` 里临时翻转一个空闲 GPIO 作诊断脚（标定后删除；
      **不要**用 P4.1）。
- [ ] 相电压过零 → 中断入口延迟实测（示波器双通道：CH1 相分压节点/虚拟中性点，CH2 诊断脚）：
      分别记录注入/静止与低速旋转两种工况；用 `CMPCR2` LCDTY=41 与改小值（如 0x10、0x00）
      做对照，判断数字滤波贡献的延迟。
- [ ] `CMPIF` 置位时机确认：阈值即置位，还是过滤波后才置位（与上一项延迟一致则为过阈即置位）。
- [ ] 低速轮询 → 中断切换（`old_routine`/`zcfoundroutine()` → `enableCompInterrupts()`）
      不产生重复或丢失过零：与 `zero_crosses` 计数、示波器波形对照。
- [ ] 上述全部通过后，才允许在限流/低压/无桨条件下运行电机；在此之前不得声明
      “过零已工作”或“无感换相可用”。

## D. 中断优先级与定时器时间基（分析已完成，修复待做；见 README §4.1.3）

前置：这部分不需要接电机即可测（GPIO 翻转 + 示波器），应在 C 节之前做完。

- [ ] **优先级补丁**（当前 Direct App 全部级别 0，见 README §4.1.3(b)）：`TMR0_Init()` 的
      Direct App 分支补 `PT0H=1; PT0=1;`，`directAppEnableComparatorZeroCross()` 里加
      `PCMPH=1; PCMP=0;`。改完构件重新编译并跑 `python3 tools/verify_direct_app.py`。
- [ ] **栈深度**：优先级改完后做中断嵌套压力测试（20 kHz 环 + 换相 + 过零同时发生），
      确认不溢栈（EDATA 栈 256 B，map `?STACK`），且无异常复位。
- [ ] **20 kHz 主环耗时实测**：在 `TWENTY_KHZ_IRQHandler` 入口/出口翻转一个空闲 GPIO（**不要**
      用 P4.1），测常路径与含 PID 那一拍（`PID_LOOP_DIVIDER`）的最长脉宽；应显著小于 50 µs，
      否则主环会吃满 CPU（README §4.1.3(f)）。同样测 `interruptRoutine()` /
      `PeriodElapsedCallback()` 的时长。
- [ ] **过零延迟复测**：优先级排好后再做一次 C 节的延迟测量，确认过零不再被 20 kHz 环整体推迟。
- [ ] **PWM 周期实测（B2 的一部分）**：示波器测某一相输出周期；24 kHz ⇒ 41.67 µs。若量到
      ≈83.3 µs（12 kHz），说明 `PWMA_CLKDIV` 复位值为 2，按 README §4.1.3(e) 在
      `PWMA_Init()` 里显式写 `PWMA_CLKDIV = 0x00`。
- [ ] **TMR1 时间基核对**：用已知转速（外部驱动或低速开环）核对 `commutation_interval`
      与理论值，判断是否按 README §4.1.3(d) 把 `TM1PS` 改成 `CPU_FREQUENCY_MHZ - 1`
      （1 µs/tick）或把相关常量×2；改前不要动这些阈值。
