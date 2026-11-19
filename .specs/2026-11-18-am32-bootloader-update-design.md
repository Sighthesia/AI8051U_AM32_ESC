# Spec Contract: AM32 ESC 自定义固件更新通道

- **Created**: 2026-11-18
- **Status**: DeepSeek-fast audit complete; revised design drafted; waiting for explicit user approval before implementation
- **Target repositories**: `/home/Sighthesia/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC`; FC `/home/Sighthesia/0_Files/Producing/Hardware/MCU/Infineon/ardupilot-escbus` branch `feat/escbus-fc`

## 1. Core Objective

通过手工 ISP 安装 AI8051U 专用 AM32 bootloader，之后由地面站经 MAVLink `SERIAL_CONTROL`、飞控和现有 ESC Bus 将用户自定义应用固件透传到单台指定 ESC，不依赖 ESC Configurator。

## 2. User Decisions

- [x] **D-01**: Bootloader 首次安装由用户经 STC ISP 手工完成；后续应用镜像才经飞控透传。
- [x] **D-02**: 飞控到地面站的输入使用 MAVLink `SERIAL_CONTROL`，ESC 侧复用现有总线；要求实现 ESC update mode 锁定，不与普通 CTRL/TEL 并发。
- [x] **D-03**: ESC 每次复位后在有界时间窗口等待带目标 UID 的进入握手；不使用 EEPROM 持久 update 标志。
- [x] **D-04**: UID 用于初始目标登记；俯视、机头向上，从 45°顺时针起，首台遇到的电机标为维护 1 号，继续顺时针；该维护标签不重定义现有 ESC Node ID。
- [x] **D-05**: 开发中不实际刷写，不发送电机/油门命令，也不操作硬件。

## 3. Hard Constraints & Safety Rules

- [ ] **C-01**: 当前产品 DirectApp 从 `0xFF0000` 启动；所参考 bootloader 要求应用从 `0xFF1000` 启动并在 Keil C251 使用 `INTVECTOR(0x1000)`。不可仅平移 HEX 数据代替正确的向量/中断重定位构建。应用仅在 bootloader manifest 完整匹配时启动。
- [ ] **C-02**: 参考 bootloader 源码为 `ref/Icey7122_AM32_AI8051U/AM32_Bootloader_AI8051U`；必须审阅源码许可证/来源、目标芯片、时钟、引脚和 memory map。参考实现当前 P1.1 输入未接到产品板。
- [ ] **C-03**: 设置页 `[0xFFF800,0x1000000)` 绝不可擦写；Flash/IAP 页 512 字节，须验证 app 地址范围、尾页边界与校验后跳转。
- [ ] **C-04**: 现有总线在电气上非 RS-485；单节点响应、共享二极管回传、TX/RX方向及其它 ESC静默须通过代码和网表审查，任何物理结论仍需另行授权的测量。
- [ ] **C-05**: 更新只允许 Disarmed 且安全开关允许的状态；更新期间所有 ESC 输出强制为零、关闭正常控制发送；异常退出仍保持零输出，恢复需显式退出/重启。
- [ ] **C-06**: 保持现有 DirectApp 安全闸门和 10% ESC PWM ceiling；更新流程不能产生电机输出。
- [ ] **C-07**: 不依赖“UID 当前已能经 ROM ISP 读取”的假设；先经官方 STC 文档和现有 stcgal 的 AI8051U/STC8D 实现确认，失败时 UID 应由 bootloader HELLO 返回并在现场显式登记。
- [ ] **C-08**: 保留现有归档 HEX 和 Node 身份；维护标签与 pictured-motor/ESC Node 分别记录，不自动更改地址映射。
- [ ] **C-09**: 在设计明确之前不得写 IAP update marker 或执行任何 destructive flash operation；single-bank 更新无自动回滚保证。

## 4. Findings & Risks

- 本地 bootloader `bootloader/main.c` 当前使用 `USE_P11`、19200 baud bit-banged 8N1、app start `0xFF1000`、settings `0xFFF800`，通过 `INTVECTOR(0x1000)` 建立目标应用向量布局。`checkForSignal()` 依 pin 电平和软件 reset 判断启动，源码无 UID 定向机制。
- 产品 `targets.h` 明确 P1.1 未接线；现总线 P1.6 是 RX，P1.7 是共享 diode TX 路径的候选，产品 ESC 固件当前只接收不发送。总线 500 kbaud 8-O-1，与参考 bootloader 19.2 kbaud 不同。
- 当前 ESC Bus `NODE_CMD/NODE_INFO/NODE_ACK` 仍未实现。需要新定义隔离的 update framing；不可把已有 compact CTRL 当成管理帧。
- FC `AP_ESCBase` 运行线程拥有串口；通用 SERIAL_CONTROL 直写该 UART 会冲突。必须让 AP_ESCBase/专用状态机托管串口，GCS 只发起有校验的 session 操作。
- STC AI8051U 手册/官方资料标明 CHIPID0..6 为全球唯一 MCU ID；当前 vendored `stcgal` 的 STC8D 类尚未看到 UID extraction，精确 ROM ISP 响应需核实。
- Reference bootloader source license/reuse provenance 尚待核实。现阶段只可在草案中引用路径，不可复制代码。

## 5. Acceptance Criteria (provisional until approved design)

- [ ] **AC-01**: 明确并验证 bootloader app relocation/INTVECTOR(0x1000)，为新 bootloader 兼容镜像单独构建归档；原有 DirectApp 与历史 HEX 不覆盖。
- [ ] **AC-02**: 新 HEX validator 检查 Intel HEX checksum、目标 base、image range `0xFF1000 <= addr < 0xFFF800`、reset/vector和SHA256；拒绝设置页覆盖与错误 boot ABI。
- [ ] **AC-03**: Host-only 测试覆盖 UID 握手、非目标拒绝、入口超时运行原应用、session nonce、帧 CRC、块次序/重复/重试、中断、ABORT、RUN、单节点应答和 512-byte IAP边界。
- [ ] **AC-04**: FC 更新接口仅 Disarmed/安全允许时进入；更新期间AP_ESCBase锁串口、强制六节点零输出并停止普通控制/遥测；链路超时、MAVLink中断或目标异常均 fail-closed。
- [ ] **AC-05**: UID映射表经人工确认记录 `{UID, maintenance_label, pictured_motor, ESC_bus_node, firmware_track}`；维护标签到图示电机顺序固定为 `[1,4,6,2,3,5]`。
- [ ] **AC-06**: 确认 ESC TX 二极管总线回传电气安全和 non-target 静默后才提出硬件验证计划；源代码/模拟器测试不冒充硬件验证。
- [ ] **AC-07**: 两仓共享协议与向量保持一致，运行 `tools/escbus/check_sync.py`；新镜像归档独立目录、build log、source commit、patch、SHA256。
- [ ] **AC-08**: 全过程不刷写、不连接串口硬件、不复位 ESC、不发送 throttle/motor command；后续物理测试须单独授权。

## 6. Execution & Verification Log

- [x] 读取 ESC、FC 两边 `AGENTS.md` 并确认当前分支。
- [x] 检查本地 AI8051U bootloader、DirectApp启动/链接设置、现有 STC ISP wrapper、ESC Bus源文件和FC AP_ESCBase/SERIAL_CONTROL处理。
- [x] 用户确认 ISP bootstrap、FC透传、SERIAL_CONTROL、现有总线、UID握手等待和45°顺时针维护编号。
- [x] 写出完整设计草案：`docs/superpowers/specs/2026-11-18-am32-ai8051u-bootloader-passthrough-design.md`。
- [x] DeepSeek-fast 独立审计完成；将P0-1..P0-4及P1-1..P1-9纳入 `docs/superpowers/specs/2026-11-18-am32-ai8051u-bootloader-passthrough-design.md` v2；维护角顺序由 AP 源码角度复核为 `[1,4,6,2,3,5]`。
- [ ] 用户明确批准修订版设计（“继续”仅确认修订，不视为实现批准）。
- [ ] 编写 implementation plan；仅批准后实现。
- [ ] 运行主机/协议测试和静态安全检查；不操作硬件。
