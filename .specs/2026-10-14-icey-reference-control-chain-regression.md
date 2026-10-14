# Spec Contract: Icey Reference Control-Chain Regression

- **Created**: 2026-10-14
- **Status**: In Progress
- **Target Files/Modules**: `app/Src/main.c`, `app/Mcu/8051u/`, `app/Inc/targets.h`, `app/Src/esc_serial.c`, `app/Mcu/8051u/Src/uart.c`, build/profile gates

## 1. Core Objective

建立一个以 `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18` 为控制链基线的 AI8051U 固件，恢复参考工程的启动、20kHz 主循环、TMR0 换相、TMR1 间隔计时器、比较器零交叉和 PWM 控制结构，同时保留当前已经完成的 UART1 控制总线、9 字节 KISS 油门帧、节点寻址控制台和双目标构建能力。

本轮只交付 Stage 1 基线。低边 `CCnNE` 编码、ENABLE 回读等待、ADC 采样具体时序等与参考工程不同的硬件决策记录为 Stage 2 对照项，不在 Stage 1 中混合修改控制算法或引入新的诊断路径。

## 2. Hard Constraints & Negative Rules (Non-negotiables)

- [ ] **C-01**: Stage 1 的 AM32 控制结构以 `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18` 对应的 `main.c`、`peripherals.c`、`commutate.c`、`phaseouts.c`、`stc8051u_it.c` 为唯一控制基线；只做 C251、当前板引脚和工程入口适配。
- [ ] **C-02**: 保留 UART1 重映射到 P1.6/P1.7、TMR2 波特率发生器、RX/TX 环形缓冲、TI 清零后写 SBUF 的发送顺序和回环抑制逻辑。
- [ ] **C-03**: 保留 9 字节广播油门协议：`0x0F`、四字节 eRPM、共享 throttle、counter、异或校验和 CRC8；节点从自己的 eRPM 槽读取数据。
- [ ] **C-04**: 保留 `@<node>` / `@*` / `@0` 控制台寻址、未命中节点静默、应答式 console 和 `stop/resume/ping/status/report/?` 命令行为。
- [ ] **C-05**: Stage 1 不把当前实验性的 `ESC_TMP_PROD_CONSOLE`、P3.1 ISR 负载探针、10kHz 降频、power-bringup 命令或服务镜像分支注入参考控制链；这些功能必须与控制基线隔离或暂不参与 production 构建。
- [ ] **C-06**: ADC 最小适配使用当前板真实引脚 P0.6/ADC14（电流）和 P1.0/ADC0（母线）；不得沿用参考工程把 P1.6/P1.7 配成 ADC，避免破坏 UART 总线。
- [ ] **C-07**: 不改变当前双目标 A/B 节点头、production 默认 profile、C251 内存模型、向量布局和工程文件登记规则。
- [ ] **C-08**: 不删除或回滚用户已有的无关工作区修改；参考控制链替换只触及本任务列出的模块。

## 3. Atomized Acceptance Criteria (Checklist)

- [ ] **AC-01**: `tools/build-app.sh` 可构建 AM32 与 AM32_B 两个 production 目标，0 C 编译错误、0 C 编译 warning。
- [ ] **AC-02**: 生成的 ISR 仅使用参考控制链所需的 TMR0 COM、UART1、ADC、TMR4 主循环和比较器入口；Stage 1 不再使用 10kHz 替代 20kHz。
- [ ] **AC-03**: `initCorePeripherals()` 的控制外设初始化顺序与参考工程一致：时钟、GPIO、比较器、UART1、PWMA、TMR0、TMR1、TMR4、ADC，且 PWM 复位状态为全关断。
- [ ] **AC-04**: `phaseouts.c` 六步换相的相序、浮空相选择、COM 事件和 PWM 输出组合与 Stage 1 选定的参考基线逐步对照并有差异清单；不把低边/ENABLE 的 Stage 2 结论伪装成 Stage 1 已验收。
- [ ] **AC-05**: TMR0 换相回调、比较器过零滤波、TMR1 间隔测量和 20kHz AM32 主循环之间的调用路径可静态核对，无重复 `startMotor()` 触发或新建的高频 ADC 软件启动路径。
- [ ] **AC-06**: UART host tests 继续通过；向 UART 注入合法 9 字节帧后，输入值和 node-specific eRPM 更新；坏 CRC、坏异或、重复 counter、溢出和非法寻址不改变电机输入。
- [ ] **AC-07**: service console 的 `@1 ping`、`@1 status`、`@1 report` 继续使用现有 UART 传输层和节点静默语义；console 不向生产镜像增加主动日志。
- [ ] **AC-08**: ADC 静态配置确认 P0.6/P1.0 与 UART P1.6/P1.7 不冲突；ADC 结果宽度、volatile 共享变量和母线/电流换算可编译并可由后续上板测试验证。
- [ ] **AC-09**: Stage 2 对照记录明确列出：低边 `CCnNE` 与 Icey 字码的差异、ENABLE 回读轮询与参考直接写入的差异、ADC 触发方式差异；Stage 1 代码中每一项差异都有唯一落点。
- [ ] **AC-10**: `git diff --check`、工程源文件登记检查、image profile 检查和 Python host tests 通过；构建产物不入库。

## 4. Edge Cases & Boundary Conditions

- UART 收发与 KISS 油门共线：TX 突发期间 REN 关闭，接收丢帧必须通过下一个 `0x0F` 重新同步，不得把回环字节当作油门。
- 两颗 MCU 同时收到广播油门帧，但只有被点名节点应答 console；`@0`/`@*` 不应答。
- P1.6/P1.7 不能被任何参考 ADC 初始化代码改成模拟输入。
- 复位和 `allOff()` 必须使 PWM 输出保持已知安全状态；Stage 1 不假定 ENABLE 回读修复已经合入。
- C251 `int` 为 16 位；控制时序、ADC 标度、波特率重载和 AM32 32 位计算必须显式使用正确宽度。
- 参考工程中的 bootloader、servo/ushot/DMA 输入、旧 P3.0/P3.1 软件 UART 不进入本次 production 控制链。

## 5. Execution & Verification Log

- [x] 完成需求分类与 Stage 1/Stage 2 边界确认
- [x] 完成当前实现与 Icey 参考工程的只读差异调查
- [ ] 写入并提交 Stage 1 设计文档
- [ ] 创建实现计划
- [ ] 恢复参考控制链并隔离当前实验性诊断改动
- [ ] 保留并接回 UART/KISS/寻址 console
- [ ] 双目标构建与静态门禁
- [ ] host protocol tests 与代码差异审计
- [ ] 更新 Stage 2 对照记录并提交实现
