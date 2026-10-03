# Spec Contract: AI8051U 普通直烧固件启动修复

- **Created**: 2026-10-01
- **Status**: Completed
- **Target Files/Modules**: `app/`, `tools/`, `AGENTS.md`, `.specs/`

## 1. Core Objective

在不引入 AM32 bootloader 的前提下，让 AI8051U 普通直烧镜像能够可靠从
`0xFF0000` 启动，并用可示波器验证的信号证明固件已经进入 `main()`、完成
时钟初始化并进入 20kHz 运行态。

## 2. Hard Constraints & Negative Rules

- [x] **C-01**: 保持普通直烧布局：app 入口为 `0xFF0000`，不改为 `0xFF1000`。
- [x] **C-02**: 本阶段不加入 AM32 bootloader，不改变编译期默认参数策略。
- [x] **C-03**: AM32 电机控制逻辑不因 bring-up 修复而改变；诊断代码必须有明确编译开关。
- [x] **C-04**: 参考 `docs/ref/Seekfree_AI8051U_Opensource_Library` 的普通 AI8051U 启动链，参考
  `docs/ref/Icey7122_AM32_AI8051U` 仅用于区分 bootloader 布局，不改 `docs/ref/**`。
- [x] **C-05**: 不覆盖用户已有的无关工作区修改；构建产物不入库。

## 3. Atomized Acceptance Criteria

- [x] **AC-01**: 找到并记录当前 P3.0/P3.1 高电平、LED 无闪烁的可证伪根因。
- [x] **AC-02**: 已使用此前验证正常的普通 AI8051U 对照工程，排除芯片/ISP/普通启动链；本次不重复测试。
- [x] **AC-03**: AM32 app 普通直烧配置保留正确的复位向量和 `0xFF0000` 相对 HEX 地址。
- [x] **AC-04**: bring-up 诊断中 P3.1 阶段信标和 P3.0 存活方波在硬件可区分，且不与 ISP 上电条件冲突。
- [x] **AC-05**: A/B 两个 target 构建通过，`0 Error(s)`，没有新的编译期 C 类 warning。
- [x] **AC-06**: 默认仓库配置恢复为普通固件，文档明确普通直烧与 AM32 bootloader 镜像不能混用。
- [x] **AC-07**: 完成一次中文 conventional commit，并保留可复现的验证命令与结果。

## 4. Edge Cases & Boundary Conditions

- 仅看到 P3.0 某一时刻为高不能证明没有心跳，必须观察完整周期；P3.1 在信标结束后本来保持高。
- 普通直烧镜像若已烧到带 bootloader 的芯片，bootloader 仍可能拦截启动；需明确擦除/替换关系。
- P3.0/P3.1 是 ISP 排针脚；bring-up 模式下不得连接会主动驱动 P3.0 的 USB 转串口 TX。
- 外部 40MHz 晶振失败时不得运行期切换到错误时基；诊断必须能区分“未进 main”和“时钟故障”。

## 5. Execution & Verification Log

- [x] 建立最小普通 AI8051U 启动对照
- [x] 锁定根因并实施修复
- [x] 构建 A/B 普通与 bring-up 配置
- [x] 更新文档与烧录说明
- [x] 提交并审计验收清单

## 6. Verification Evidence

- 根因：AM32 bring-up 在 `initAfterJump()` 前配置 P3/P4，未先设置 `EAXFR`；扩展 GPIO 配置被静默忽略；同时长信标未喂看门狗，会在阶段 2/3/4 中途复位。
- 修复：`app/Src/main.c` 在 `escHeartbeatInit()` 前设置 `EAXFR = 1`，并在 `beaconDelay()` 外层单位循环中喂狗；均仅诊断编译路径生效。
- 默认调试串口 A/B：`code=15974 const=1452`，`0 Error(s), 32 Warning(s)`，编译期 C 类告警 0，HEX 载荷 17426 字节。
- 关闭调试串口的 bring-up A/B：`code=15048 const=1372`，`0 Error(s), 32 Warning(s)`，编译期 C 类告警 0，HEX 载荷 16420 字节。
- 启动布局：HEX 仍为 `0x0000` 相对地址，由 STC BSL 写入 `0xFF0000`；未引入 bootloader。

## 7. Follow-up: P3.0/P3.1 Debug UART

- **Status**: Implemented, **hardware verified 2026-10-03**
- 保留 UART1 `P1.6/P1.7` 作为飞控控制总线。
- P3.0/P3.1 新增独立软件 UART，目标为 `19200 8N1`。
- P3.0 的 8Hz 心跳和 P3.1 阶段信标在调试串口启用时关闭。
- 软件 UART 使用 P3.0 外部下降沿唤醒和 TMR3 采样/发送，不占用 UART1、TMR0、TMR1、TMR2、TMR4。
- 默认波特率为 `19200 8N1`；发送启动行 `AM32 debug UART ready`，支持 `?` 和 `status` 命令。
- 调试串口版构建结果：A/B `code=15974 const=1452`，`0 Error(s), 32 Warning(s)`，编译期 C 类告警 0；新增警告为预期的两个向量槽 L30。

## 8. New Request: Runtime Parameter Write and Motor Test

- **Status**: Completed
- 通过 P3.0/P3.1 调试串口增加参数写入命令，例如电机节点/编号。
- 增加受保护的电机启动测试命令，用于台架验证，不得绕过 nFAULT、功率级默认关闭、解锁和信号超时保护。
- 已确定参数写入 Flash，掉电后仍保留；这会废止当前“参数只来自编译期常量、不做参数 NVM”的约束，需要新增参数页、擦除/写入、校验、版本和恢复默认流程。
- 已确定固定占空比测试使用串口双命令授权：`test arm` 后才能执行 `test run <duty> <duration_ms>`，另有 `test stop`。

验证记录：

- `python3 tools/verify-runtime-config.py`：PASS
- `python3 tools/test-runtime-config-flow.py`：PASS
- `python3 tools/test-motor-test-safety.py`：PASS
- 默认调试串口 A/B：`code=18239 const=1747`，`0 Error(s), 33 Warning(s)`，编译期 C 类告警 0。
- bench 测试 A/B：`code=18085 const=1698`，`0 Error(s), 30 Warning(s)`，编译期 C 类告警 0；`tools/build-bench.sh` 完成后会恢复默认开关。
- 当前默认安全镜像仍为 `ESC_MOTOR_TEST_ENABLE=0`，不会放行电机测试；专用 bench 镜像只打开测试能力，不自动上电使能功率级。

## 9. Software UART debug console: root cause and verification

- **Status**: Implemented, **hardware verified 2026-10-03**
- 上电自检信标与握手（`AM32-AI8051U node=.. fw=.. clk=..` / `HS ... echo=..`）已在真实硬件上收到。
- 排查过程（三个真实缺陷，全部由硬件验证确认，非推测）：

  1. **发送顺序反了**（`app/Mcu/8051u/Src/uart_bringup.c`）。8051 模式 0 必须是
     「清 TI → 写 SBUF → 等 TI」，原写成「等 TI → 清 TI → 写 SBUF」，而 init 刚把
     `TI` 清零，第一个字符就永久卡在 `while(!TI)`，一次都没启动发送。症状是 TX 脚
     停在空闲高电平，和「硬件没接/固件没跑」完全一样。

  2. **INT4 优先级写错寄存器**（`app/Mcu/8051u/Src/debug_uart.c`）。`PX4/PX4H` 是
     `IP2^4/IP2H^4`，即 **TMR4（20kHz 主循环）** 的优先级位；厂商头
     `stc8051u_32bit.h` 全文**没有定义 INT4 的优先级位**（`IP3/IP3H` 只有
     `PI2S/PRTC/PS4/PS3`）。原来开 INT4 时写 `PX4 = 1; PX4H = 0;`，等于每次开调试
     串口都改 20kHz 循环的优先级，而 INT4 自己停在复位值 0 级。

  3. **不同优先级的中断共用寄存器组**（`app/Mcu/8051u/Src/stc8051u_it.c`）。8051 只在
     中断进入/返回时压栈/弹栈保存寄存器组，所以共用一组的中断必须同级。原先
     ADC（级别 2）/INT4（级别 0）/TMR3（级别 2）都在 bank 3 → INT4 被 ADC 抢占时
     寄存器被踩烂，起始边沿检测彻底失效。已重排为「同组同级」。

- 顺带修掉：软件 UART 发送改环形缓冲（原先每字节自旋 521µs 且期间 `EX4=0`，
  一行 40 字符 = 主循环停 21ms、接收全聋）；`build-bench.sh` /
  `build-uart-bringup.sh` 收尾会覆盖默认 hex（已改为先恢复开关再重建）。

- **方法论教训**（连错三次，已沉淀为 `.skills/bisect-image-must-be-true-subset.md`）：
  二分镜像必须是目标镜像的**真子集**。三次「二分结论」都源于脚手架自身缺陷 ——
  级别 2 漏喂看门狗（板子每 314ms 复位）、漏调 `loadEEpromSettings()`（20kHz 循环
  读到未初始化的 `eepromBuffer`）。测的是脚手架，不是被测代码。

- 经验沉淀：`.skills/8051-uart-send-order.md`、
  `.skills/8051-isr-register-bank-sharing.md`、
  `.skills/stc-ai8051u-verify-irq-priority-register.md`、
  `.skills/bisect-image-must-be-true-subset.md`。

- 默认调试串口 A/B：`code=18408 const=1747`，`0 Error(s), 33 Warning(s)`，编译期 C 类告警 0。

## 10. 软件复位验证（2026-10-03）

- 默认镜像持续监听，观察到**周期性重启**（实测周期 ≈533ms），每周期仅输出
  一行 `AM32 debug UART ready`。→ `NVIC_SystemReset()` 现在确实执行软件复位，
  不再是 `while (1)` 永久挂死。
- **每周期只有一行**说明固件每次都走到 `initCorePeripherals()` 之后的第一句
  调试输出，随后就被复位，来不及发信标与 boot report。
- ⚠ **仍待查清**（不是本次改动的回归，但影响「调试口能否持续使用」）：
  - 复位源未定：533ms 既不等于信号超时路径（tune 600ms + 解锁 1s + 超时 0.5s
    ≈2.1s），也不等于看门狗 314ms + 启动。可能来自 `playStartupTune()` 期间的
    看门狗，或来自 `armed` 被置 1 后走 0.5s 分支。
  - 需示波器/串口记录区分：若每周期能看到 `AM32 debug UART ready` 之后紧跟
    一串乱码或半行信标 → 看门狗在 tune 中途复位；若只有干净的一行 → 软件复位
    在很早期发生。
  - 判据参考：`playStartupTune()` 首行 `__disable_irq()` + 3×`delayMillis(200)`
    = 600ms 关中断；`playInputTune()` 300ms；`cell_count` 为 6 时解锁播音 6 次。
- 结论：软件复位功能**已验证生效**；重启周期本身属上游「信号超时即复位」设计
  的正常表现，接飞控发 KISS 帧后 `signaltimeout` 被清零即不再触发。

## 11. 重启周期排查进展（2026-10-03）

现象演进（默认镜像，持续监听）：
- 533ms/周期，**无 `RST` 诊断行** → 诊断代码确已编入镜像（HEX 内含 `RST `/`armed-timeout`/
  `idle-timeout` 字符串），故复位不来自 `NVIC_SystemReset()` 的两条判据。
- 修正看门狗分频注释（`PS=4` 实为 **98.3ms** 而非 314ms，公式少乘一次 2）并在
  `delayMicros()` 每轮末尾喂狗后 → 周期变成 **2740ms**，仍无 `RST` 行。

已排除：
- ❌ 看门狗在长延时窗口内溢出：`delayMicros`(@0x4B9D) 内含喂狗指令 @0x4BBE，
  `delayMillis`(@0x554B) 内含 @0x5558，`IWDG_Init` 内含 @0x5787（`SETB 0xC1.4`）。
  17 处喂狗点全部落在预期函数内（main/tenKhzRoutine/sounds/debugUart/delay*）。
  ⚠ 编码是 C251 的 `A9 D4 C1`，不是 8051 常用的 `D2 C4` —— 按后��搜索会得出
  「喂狗从未生成代码」的错误结论。
- ❌ `armed=1` 异常：无飞控帧时 `adjusted_input` 恒 0，1 秒后解锁是**上游设计**
  （台架零油门静置），`main.c:1373` 处。
- ❌ `playStartupTune` 走 600ms 分支：出厂 tune 表全 0 → `tune[0]=0 != 0xFF` →
  实际走 `playBlueJayTune()`，而它从 i=4 起读到 `tune[4]==0` 立刻 break，几乎不耗时。

未决：
- 2740ms 与两条判据的时间线（A=1800ms / B=3900ms）都不吻合，且**无 RST 行**，
  说明复位源仍未确定。候选：`playInputTune()` 期间 300ms 关中断窗口、
  `playStartupTune` 结尾到主循环之间的窗口、或 BSL/ISP 相关复位。

## 12. 重启循环根因确认（2026-10-03）

**轨迹实测**：`ESC_BOOT_STEP` 输出 `234` 后停住 → 固件卡在步骤 5
（`escSerialBootReport()`），**不是**信号超时判据造成的复位。

**根因**：`app/Mcu/8051u/Src/uart.c` 的 `escSerialWrite()` 是无界忙等且不喂狗：

```c
SBUF = buf[i];
while (TI == 0) { _nop_(); }   /* 无超时、无喂狗 */
```

只要 UART1 的 `TI` 不置位，整块板子就永久卡死在那里。这一条解释了前面所有现象：

- 关看门狗后**只输出一次**启动信息、LED 常亮、**没有每秒信标**
  （信标在主循环里发，主循环根本没走到）；
- 开看门狗时变成「卡住 → 不喂狗 → 157ms 后看门狗复位」的循环，周期 ≈2.74s；
- **之前连续多轮看不到 `RST` 诊断行**，因为压根没走到那两处判据 ——
  我把「没看到诊断行」误当成「判据没命中」，方向就错了。

**修复**：等待加上界（60000 次自旋 ≈15ms，而 @115200 只需 87µs/字节）并在等待
期间喂狗；超时就放弃本帧继续，绝不把板子挂死。

⚠ UART1 的波特率配置经核对与 SDK 一致（`AUXR |= 0x15` = S1BRT + T2x12 + T2R），
所以「`TI` 为何不置位」本身仍待查 —— 但健壮性修复已让这个问题不再有破坏性。
修好后若信标出现，说明 UART1 只是边缘情况；若仍无信标，则 UART1 确实不工作，
需单独排查（它只影响 KISS 油门接收，不影响 P3.0/P3.1 调试口）。

构建 `code=18720 const=1829`，`0 Error(s), 33 Warning(s)`，编译期 C 类告警 0。

## 13. 2.7 秒重启循环：确认是上游行为（2026-10-03）

修复 UART1 之后，`RST` 诊断行终于出现了，读数把整条链锁死：

```text
2345678 → 信标正常 → RST armed-timeout st=20228 armed=1 cell=0 vin=211 tenk=2028 → 重启
```

逐字段判读：

| 字段 | 含义 |
| --- | --- |
| `2345678` | 启动序列**全部走通**，UART1 卡死已修 ✓ |
| `st=20228` | 阈值 20000，刚过一点 |
| `armed=1` | **确实解锁了** —— 无飞控帧时零油门静置 1 秒即解锁（上游给台架留的路径） |
| `cell=0` | 电池电压 ≈0 → `cell_count = vin/370 = 0` → 解锁播音 `for` 循环**一次都不跑** |
| `vin=211/160` | 母线仅 2.11V / 1.60V —— 台架只接 MCU 域 5V，未接电池 |
| `tenk=2028` | 与 `signaltimeout=20228` 对不上，20kHz 中断丢帧约 10%（接电后需复测） |

**结论**：解锁后 0.5 秒收不到信号就软件复位 —— 这是**上游 AM32 的设计**，不是缺陷。
台架上唯一会清 `signaltimeout` 的是播音函数，而 `cell_count==0` 时播音不执行，
于是无人清零 → 必然复位。接上飞控发 KISS 帧（`esc_serial.c:213` 会清零）后不再触发。

⚠ 同批修掉一个自己引入的诊断 bug：启动轨迹的步骤 8 原本放在 `while(1)` 循环体里
  **每圈都发**，主循环远快于 TMR3 移位速率 → 发送缓冲永远排不空 → 满屏 `888888…`
  把调试口自己堵死。已改为只在第一圈发。

⚠ 另一个方法论教训：**「诊断信息缺失」本身就是最强的线索**。多轮里我把
  「没有 RST 行」读成「判据没命中」，方向就错了 —— 实际是「根本没走到那里」。
  定位卡死应该**一开始就上启动轨迹**，而不是在时序上反复推算。

