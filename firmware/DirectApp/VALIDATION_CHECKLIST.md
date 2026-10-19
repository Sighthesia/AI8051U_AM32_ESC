# AI8051U Direct App 验证清单（中文）

## A. 单路限流、无桨验证（先做这一路，禁止装桨）

前置：限流电源，建议 12V/0.5A；电机不接或电机空载但无桨；示波器/万用表。

- [ ] 烧录 HEX 首地址为 0；STC-ISP IRC 频率设 40 MHz；EEPROM 区覆盖 0xFFF800。
- [ ] 上电后 P3.5 (ENABLE) = 0 V；P0.0-P0.5 = 0 V。
- [ ] P4.1 LED1 为 2 Hz 心跳灯（每 250 ms 翻转）；量 10 个周期 ≈ 5.0 s 可粗验 40 MHz（B2，见 README §5.6）。
- [ ] B1 判定实验（独立一次烧写，见 README §6 B1）：烧 `DIRECT_APP_B1_PROBE=1` 构建，LED1 改为镜像
      `CMPRES`，每秒熄灭 100 ms 表示程序在跑；按 §6 步骤 A/B/C 判定比较器负端是否接上虚拟中性点。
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
      B1 成立（需改板/换封装）。
- [ ] 仅在 B1-B5 全部解决并上机实测通过后，逐个置 `DIRECT_APP_Bx_*_CLOSED=1` 与 `DIRECT_APP_MOTOR_ENABLE_ACK=1`。

## 明确未验证

DShot、PWM 油门捕获、CN3 配置协议、过流/过压/温度保护、有感/无感闭环、可飞。
