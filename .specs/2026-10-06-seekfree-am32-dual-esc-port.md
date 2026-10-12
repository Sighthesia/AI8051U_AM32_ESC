# Spec Contract: Seekfree AI8051U 双路电调 AM32 移植

- **Created**: 2026-10-06
- **Status**: In Progress
- **Target Files/Modules**: `app/`, `tools/`, `AGENTS.md`, `.specs/`

## 1. Core Objective

以 `docs/ref/AI8051U_BLDC_Project/SEEKFREE_AI8051U_BLDC` 为 AI8051U 工程与底层 SDK 基础，
按 `docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel` 将固件移植到两颗并联控制总线的
AI8051U 上；保留 AM32 2.21 的换相、启动、闭环、保护等电机控制逻辑，将硬件访问替换为
本板 HAL，并实现总线广播收帧、节点寻址和应答，形成可分别构建 U1/U5 的双路固件。

## 2. Hard Constraints & Negative Rules

- [x] **C-01**: 源码移植对照及静态函数门禁通过；实际电机行为仍待硬件验证。
- [x] **C-02**: Seekfree SDK 已 vendored，应用 HAL 位于 `app/Mcu/8051u/`；项目检查通过，未改 SDK。
- [x] **C-03**: 两目标使用同一控制源码，编译期节点地址不同；双目标项目与映像门禁通过，实际双节点运行待验证。
- [x] **C-04**: 引脚映射和外设所有权已按网表/芯片资源静态核对；晶振、波形和模拟量实测仍待完成。
- [x] **C-05**: 控制总线 RX 广播并联，两颗 MCU 都解析广播帧；应答必须按节点地址只由被点名节点发送，避免两路 TX 在二极管或总线上叠加。用户已确认：油门帧广播接收，命令使用 `@1`/`@2` 点名，`@0`/`@*` 广播执行且不应答。
- [x] **C-06**: 默认参数静态表与 production profile 检查通过；无运行期参数写入路径进入生产镜像。
- [x] **C-07**: 两目标构建日志为 0 error、零 C 编译 warning；链接器 warning 按 L16/L30 分类。
- [x] **C-08**: 工程检查确认源文件在两个 target 登记；构建产物目录被忽略且未暂存。

## 3. Atomized Acceptance Criteria

- [x] **AC-01**: 双目标构建完成，U1/U5 对应 HEX 与 MAP 通过映像配对门禁。
- [x] **AC-02**: 内部 IRC48M 时基及相关外设配置静态接入；IRC 频率和延时精度仍待上板测量。
- [x] **AC-03**: 六路 PWM、死区、ENABLE/nFAULT、比较器及 ADC HAL 已静态接入；电气波形和模拟标度待实测。
- [x] **AC-04**: 函数矩阵、源符号与排除输入路径静态检查通过；实机控制行为未验证。
- [x] **AC-05**: 五个向量、共享状态 volatile 契约及静态中断门禁通过；实时延迟/负载未测。
- [x] **AC-06a**: 9 字节广播帧解析、CRC/计数/槽位拒绝及输入注入通过静态门禁和 host protocol tests；非法帧不改变输入/应答状态。
- [ ] **AC-06b**: 两颗 MCU 的物理广播接收、电气共享总线和双节点同时运行验证待上板完成；host/static 结果不代替物理验收。U1 service `@1 ping` 已实测返回 `PONG node=1 fw=2.21`；production 物理持续 KISS 接收/双节点仍未完成。
- [x] **AC-07**: 寻址/广播静默及恢复限制由 host protocol gate 覆盖；真实共享总线应答仍待验证。
- [x] **AC-08**: 输入注入和信号超时语义通过源门禁及协议 host tests；失联电机行为仍待实测。
- [x] **AC-09**: 两目标节点头、输出名和 image/MAP 配对静态校验通过。
- [x] **AC-10**: production profile 开关、映像符号与协议发送路径门禁通过；service 为应答式 console，硬件总线行为待验证。
- [x] **AC-11**: 双目标构建 0 errors、零 C warning；35 条均为 L16/L30 链接器 warning（L16=30、L30=5，当前构建输出）。
- [x] **AC-12**: 函数矩阵、网表 pin map、协议逐字节说明和上板验证记录已具备；当前实测记录见 `docs/bringup/power-bringup.md`、`.skills/stc-ai8051u-power-fault-analysis.md` 和 `docs/port/am32-deviation-matrix.md`。

## 4. Edge Cases & Boundary Conditions

- 两颗 MCU 同时收到广播帧，但只有被寻址节点允许发送应答；未被点名节点必须保持静默。
- 应答发送期间的 UART 回环、接收缓存溢出、半帧、坏 CRC、重复计数和重新同步不能造成错误油门或错误解锁。
- nFAULT 低电平时立即瞬时关断（allOff + 解除 armed），引脚回高后自动恢复，不锁存、不停机；复位默认 ENABLE 低电平。
- BEMF 只能通过硬件比较器处理，不能误把 P4/P5 BEMF 引脚当成 ADC 退路。
- PWM 换相后的预装载位必须通过 COM 事件生效，不能用普通 UG 事件替代。
- 48MHz 计算、ADC 5V 参考、母线分压和电流标度不能发生 16 位整数回绕或单位缩放错误。
- 参考工程和 AM32 中的同名文件若职责不同，必须按硬件层/控制层边界合并，不得直接覆盖导致控制逻辑漂移。
- 当前工作区已有用户删除 `docs/bringup/ai8051u-am32-validation.md` 的未提交变更，实施时保留，不回滚。

## 5. Execution & Verification Log

- [x] 读取现有移植契约与设计书
- [x] 确认参考工程和网表路径
- [x] 用户确认本契约中的“广播收帧 + 按地址应答”协议范围
- [x] 用户确认 FC->ESC 油门帧采用字段表定义的 9 字节格式
- [x] 用户确认架构设计基线
- [x] 完成书面设计文档
- [x] 书面设计基线已确认并按任务实施（不要求用户审批设计文档）
- [x] 完成架构设计与文件边界
- [x] 完成工程骨架和硬件 HAL（静态/构建验证通过，物理验证待完成）
- [x] 完成 AM32 核心接入（静态矩阵通过，电机行为待实测）
- [x] 完成串口协议与双目标构建（host gate 通过，物理总线待实测）
- [x] 运行静态检查与 C251 构建门禁
- [x] 更新契约勾选项并提交 conventional commit

### 2026-10-07 Task 7 verification evidence

- Passed: `tools/build-app.sh` (AM32 and AM32_B: each `0 Error(s)`, 35 linker warnings; build-contract log parser confirms zero compile-time C warnings, 30 L16 + 5 L30).
- Passed: app project, source-only build contract, both production HEX/MAP image gates, ISR vectors, ISR shared-state baseline and 10-mutation self-test, serial protocol host tests, AM32 function-matrix static gate, image profile gate, build-profile transaction tests, Python syntax compilation, and `git diff --check`.
- Production image baseline (default IRC48M clock): MAP `code=9148` bytes, HEX data-record payload of 9978 bytes, and a relative-address span of 14060 bytes per target (highest relative address `0x36EB`, span `0x36EC`; 35 linker warnings: L16=30, L30=5). Reset LJMP, vectors 1/4/5/20/21, erased slot tails, no undeclared vector, IROM boundary and target filename pairing were checked.
- Generated `app/Objects` and `app/Listings` are ignored, not staged.
- Current physical evidence: service `@1 ping` succeeds; production startup tone is audible; DRV8320 `gate on` recovers nFAULT high; latest `/dev/ttyACM1` static step 2 and step 3 captures show HOC active, LOA low, ENABLE high, and nFAULT high; a one-second step-3 repeat did not reproduce the historical repeated nFAULT lows. A full 200 ms/div script capture shows the expected approximately 382 us wake pulse followed by HOC after nFAULT recovery. `spin test 100` causes vibration without continuous rotation. The latest configured four-channel capture and interpretation are recorded in `docs/bringup/power-bringup.md`.
- Not physically verified: two-node shared-bus operation, all six gate waveforms/dead time at gate pins, comparator midpoint/zero-cross behavior, ADC scaling, 20kHz CPU budget under motor load, intermittent historical DRV8320 fault cause (GDF/OCP/CPUV versus A-low/C-high power path), and successful production closed-loop motor rotation.
