# Repository Guidance

AM32 2.21 固件移植到 **AI8051U-34K64-QFN48**，跑在五寸六旋翼**双路 BLDC
电调**上。硬件依据是 `docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel`。

## 需求与设计

| 文件 | 内容 |
| --- | --- |
| `.specs/2026-10-06-seekfree-am32-dual-esc-port.md` | 当前移植需求契约与验收记录 |
| `docs/superpowers/specs/2026-10-06-seekfree-am32-dual-esc-design.md` | 当前移植设计书（硬件事实、C251 纪律、HAL 契约、串口协议逐字节定义） |

**改代码前先读设计书。** 里面记着几处「看起来是 bug 其实是刻意」的决策，
以及几处已经踩过一次的坑。

## Skills Index

按需加载详细流程：

| Skill | 用途 |
|---|---|
| [`siglent-sds824xhd-capture`](~/.agents/skills/siglent-sds824xhd-capture/SKILL.md) | SDS824X HD 触发、SINGLE/ARM、停止帧读取、HOC/LOA/nFAULT/ENABLE 分析；必须用于示波器操作 |
| [`stc-ai8051u-power-fault-analysis`](.skills/stc-ai8051u-power-fault-analysis.md) | DRV8320 唤醒、nFAULT、静态换相和功率级故障判读 |
| [`8051-uart-send-order`](.agents/skills/8051-uart-send-order/SKILL.md) | 8051 UART 发送顺序和 TI/SBUF 约束 |
| [`stc-ai8051u-uart-bringup`](.agents/skills/stc-ai8051u-uart-bringup/SKILL.md) | AI8051U UART1 控制台和硬件串口排查 |
| [`stc-ai8051u-verify-irq-priority-register`](.agents/skills/stc-ai8051u-verify-irq-priority-register/SKILL.md) | AI8051U 中断优先级寄存器归属核对 |
| [`8051-isr-register-bank-sharing`](.agents/skills/8051-isr-register-bank-sharing/SKILL.md) | 8051 嵌套 ISR 寄存器组共享规则 |
| [`c251-wine-build`](.agents/skills/c251-wine-build/SKILL.md) | Linux/Wine 下 C251/uVision 构建和日志排查 |

## 当前实测状态（2026-10-13）

- `service @1 ping` 已实测成功。控制串口 `/dev/ttyACM0`（CMSIS-DAP 的 CDC，接 CN3）本次全程可用；两台设备都出现过「发送后无回显」，成因是本机端口被其它进程占用、或板子正在无飞控帧的 ~1.8 s 软复位窗口 —— **先 `@1 ping` 等到 `PONG` 再发下一条**，不要当成固件坏了。
- 生产镜像能听到启动蜂鸣，但连续电机旋转仍未验证成功（**注意：蜂鸣是单相驱动就能发出的，见下条低边缺陷**）。功率级本身现在已在开环下证明可用：power-bringup 的 `drag` 能让转子一格格跟随换相转动。
- power-bringup 新增 `drag <d> <ss> <nn>`（12 字符定宽：占空比 1..9%、01..50 ms/步、01..60 步，上限 3 s）与 `bemf <sss> <p>`（10 字符定宽：001..500 ms、相 0..2），配套 `tools/test-open-loop-drag.py`。两者都是强制换相，不查 BEMF；`drag` 统计比较器跳变 `z=`，`bemf` 在功率级关断后单相观察浮空相。**`drag` 已上板实测**（9% 占空比 → 转子按步进方式一格格前进、`z≈1000/s`、`nf=0`）；`bemf` 仍未实测。⚠ `z` 不是转速计，步进从 50→20 ms 时几乎不变，是振铃/噪声，不能当 BEMF 证据。
- ⚠⚠ **2026-10-13 查出「能蜂鸣但不能起转」的根因：六步换相从未使能低边返回相。** 六个 `phaseX()` 只置高边使能 `CCnE`，把对相写成了 `CCnNP`（**极性**位，不使能输出），从未置 `CCnNE`（`phaseAB` = `CCER1 0x81` = CC1E + CC2NP）；上游 `comStep` 每步是「一相高边斩波 + 对相低边常通 + 第三相悬空」。于是每步只有一相被驱动、相线没有回路，电机不产生转矩，只振动；蜂鸣可闻是因为单相斩波仍把边沿电流打进两个悬空相（电机像喇叭），**所以「能蜂鸣」是单相驱动的特征，不是功率级正常的证据**。`phaseouts.c` 已按上游组合修正为 `CCnNE`（步 1/2/3/4/5/6 非互补 `0x41/0x40/0x04/0x14/0x10/0x01`，互补 `0x45/…/0x54/0x50/0x05`），相序、方向、监视相不变；`pwm test 5`/`step N`/`drag` 新增 `lo=`（回读 CCER 里已使能的低边返回相个数，合法 ≥1，修正前 `0`）。✅ **2026-10-13 已上板验证**：`pwm test 5` / `step 1..3` / 全部 `drag` 都回 `lo=1`，且 `drag` 期间**转子按步进方式一格格前进**（相线有真实回路、相序与方向正确；修正前只振动）。详见 `docs/bringup/power-bringup.md` 的 low-side enabling self-check 与偏差矩阵 R9。
- ⚠⚠ **2026-10-13 第二个真机阻塞：`driverEnable()` 的 ENABLE 回读读不到刚写的电平。** 紧接 `SETB P3.5` 的 `MOV C,P3.5`（相邻两条指令）读到旧值 0 → 立刻 `driverDisable()` → ENABLE 只高约 300 ns，`@1 gate on` 恒回 `ERR … gate=0`，功率级永远放行不了（生产路径 `main.c:522`、启动蜂鸣 `sounds.c:83` 同样受害）。示波器单次实测：引脚 10 ns 内到 4.94 V、稳定保持 300 ns，nFAULT 全程为高 → 失败点在**回读**而非硬件（证据 `docs/bringup/artifacts/`）。旧写法 `driverFaultPresent() || 回读` 之所以能过，是那次函数调用正好垫了几百纳秒；把 nFAULT 复核移到调用方后就暴露了。**修正**：回读改为限时轮询（`DRIVER_ENABLE_SETTLE_TRIES=32` ≈3.3 µs），读到即通过、只有引脚始终不跟随才判失败；`gate on` 回包新增 `rd=`。✅ 已上板验证：`@1 gate on` → `OK node=1 gate=1 nf=0 rd=1`，随后 `pwm test 5`/`step`/`drag` 全部放行。
- DRV8320 `gate on` 的 nFAULT 唤醒低脉冲约 `382 us`，恢复高后约 `284 us` 才出现 HOC，符合唤醒后再输出门极的顺序。
- 最新静态 `step 2/3` 捕获：ENABLE 保持高、nFAULT 保持高、`lo=1`；历史 `step 3` 重复 nFAULT 低脉冲仍未复现。⚠ 修正前的捕获里「LOA 保持低」正是低边缺陷的现场证据，而**现在** C1/C2 两路探头在 `step 2` 与 `step 3` 下呈现相同形状、高电平 7.9 V（高于 5 V 逻辑脚），**说明探头标签已与当前接线不符，谈死区前必须重新核对 C1/C2 到底接在哪两个栅极脚**。
- **下一步是生产路径**：低边缺陷与 ENABLE 回读都已实测修复，功率级、相序、方向在开环下成立。**BEMF 链路也已实测打通**（2026-10-13 手拨转子：静止 21 个窗口 `z=0`、转动时 A/B/C 三相 `z` 分别到 27/174/80，`lvl` 随转子翻转；证据 `docs/bringup/artifacts/2026-10-13-bemf-hand-turn.md`）—— 因此「BEMF 进不了比较器」已被排除，而历史「生产镜像不转」的观察用的是低边修复**之前**的构建（那份固件没有转矩）。剩余未验证项只有 AM32 的自动起动与闭环换相本身（用 `tools/test-production-throttle.py` 从 CN3 发 KISS 帧验证）。
- 示波器基线：SDS824X HD `192.168.10.2:5025`、`CHDR OFF`；C1=`HOC`、C2=`LOA`、C3=`nFAULT`、C4=`ENABLE`（⚠ C1/C2 标签待复核）；`2 us/div` 看门极，`1 ms/div` 看 ENABLE/nFAULT 事件，`200 ms/div` 看唤醒和间歇故障。
- ⚠⚠ **停帧读取的固件级坑（FW 4.8.12.1.1.6.5，2026-10-13 逐条实测）**：①**不要发 `ARM`**（含 `TRMD SINGLE` + `ARM`）—— 发过之后 `WF? DAT2` 恒回 0 字节；正确姿势是只发 `TRMD SINGLE`，等触发后直接下载。②**`WF? DESC` 必须在 `WF? DAT2` 之后**，否则 DAT2 也是 0 字节。③**每个通道下载前都要各自重发一次 `WFSU SP,1,NP,0,FP,0`**，否则只有第一个通道有数据（`SP,0` 被固件拒绝）。④`OFST=0` 时 DAT2 是**有符号**码：`volts = signed(code)*VDIV/32`，`0xFF` 是 −1 码不是满量程 —— 按无符号解会把安静的 0 V 线读成假的 5 V 方波。**空 DAT2 一律是抓取失败，不是低电平证据。**

## 核心原则

- **电机控制逻辑逐字移植。** 换相、爬升、制动、方向、PID、限压、限流、
  无感闭环、启动保护、失效保护 —— 改 PID 增益、改换相时序、改状态机判据、
  改符号方向都算违规。允许动的只有：寄存器名、类型宽度、延时实现、HAL 调用名。
  每一处偏离都要有一行注释说明**为什么能不同**。
  ⚠ 边界：2026-10-13 修 `phaseX()` 的 CCER 字码**不算**改换相逻辑 —— 每步导通的相、
  相序、方向、监视相仍与上游逐字一致，改的只是「让上游要求的那一相真的导通」的
  寄存器编码（把误写的极性位 `CCnNP` 换成低边使能位 `CCnNE`）。判据：要先说得出
  上游那一步的相组合，再说得出该置哪一位；说不出就不许动。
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
  build-app.sh    构建两个 target（= production 出厂镜像，无控制台）
  build-profile.sh 按 profile 构建（production / service / bench alias / full-bringup alias / uart-bringup）
  verify-image-profile.py 静态核对 profile 映射与入库状态
  verify-isr-shared-state.py 静态核对跨 ISR 共享状态的 volatile 契约
  test-power-bringup.py      power-bringup 门极/静态 step 冒烟（需 pyserial）
  test-open-loop-drag.py     power-bringup `drag`/`bemf` 开环判别驱动
                             （无硬件可 `--selftest` / `--dry-run`）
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
- **`LED1` 是高电平点亮**：P4.1 -> LED -> R25 -> GND（R25.2 在 GND 网络内，
  2026-10-09 上板确认；旧文档“低电平点亮”的说法与网表矛盾）。
  LED 亮 = 比较器输出为 1。别看反。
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
- **默认内部 IRC48M，时钟没有运行期 fallback，这是刻意的。** 时钟源没起振时
  **不换源**，停在复位默认时钟、功率级永不放行、P4.1 打「两短一长」故障码。
  混用时基不安全：40↔48 差 20%，而 PWM ARR、换相计时器分频、
  延时系数、波特率全是**编译期**按 `CPU_FREQUENCY_MHZ` 算死的，带着错
  时基驱动三相桥是炸机。Icey7122 参考工程正是栽在这里（跑 IRC48M 却按
  40MHz 算）。有晶振的板子重新编译 `ESC_CLOCK_SOURCE = ESC_CLOCK_CRYSTAL`，
  `CPU_FREQUENCY_MHZ` 会自动跟着变成 40。

## Build

```bash
tools/build-app.sh              # 两个 target 全量重建（= **production 出厂镜像**）
tools/build-app.sh AM32          # 只建 A 路（节点 1）
```

⚠⚠ **`tools/build-app.sh` 产出的是 production 镜像，它没有调试控制台。**
`@1 ping` / `@1 status` / `@1 report` / `set node` 全部不存在，裸连控制总线
只会得到完全静默。要用控制台必须显式构建 service 镜像。service 是 UART-only
诊断镜像：关闭 PWM/ADC/比较器/TMR4，只保留 UART 控制台和 P4.1 约 1Hz 心跳，
不具备电机控制能力；production 的 AM32 控制链不受影响：

```bash
tools/build-profile.sh service    # 仅回复式 P1.6/P1.7 控制台
tools/build-profile.sh --list     # service + 明确标注的兼容 alias
python3 tools/verify-image-profile.py   # 静态核对当前 profile 映射
```

profile 由 `app/Inc/esc_image_profile.h` 里**一行**选择器决定
（`#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION`），
入库状态必须是 production。`tools/build-profile.sh <profile>` 负责
「切换 → 构建两个节点 → 把 hex 拷到 `app/Objects/<profile>/` → 恢复
production → 重建出厂镜像」，并且在重建期间**删掉默认路径上的 hex**，
所以裸烧 `tools/flash-app.sh` 绝不会静默烧进一个 profile 镜像。
诊断镜像一律要显式 `APP_HEX=`：

```bash
APP_HEX=app/Objects/service/AM32_AI8051U_service.hex tools/flash-app.sh
```

production 归档保留标准文件名：`app/Objects/production/AM32_AI8051U.hex`
和 `AM32_AI8051U_b.hex`，与 `flash-app.sh` 默认生产镜像命名一致。
`bench`、`full-bringup` 当前仅是 service console alias，不提供电机测试、LED
信标、timing probe 或运行期参数写入；需要相应硬件功能时不可使用这些 alias。
`tools/build-bench.sh` 也只生成该 console alias，不能用于台架固定占空比测试。

| target | 节点 | OutputName | 烧到 |
| --- | --- | --- | --- |
| `AM32` | 1 | `AM32_AI8051U.hex` | U1（A 路） |
| `AM32_B` | 2 | `AM32_AI8051U_b.hex` | U5（B 路） |

出厂 production 镜像
`Program Size: data=24.1 edata+hdata=865 xdata=533 const=1305 code=15600`，
34KB 程序区用了 60%，`0 Error(s), 43 Warning(s)`（L16=38 / L30=5，
**编译期零 C 告警**）。service 镜像（= 旧版「默认镜像」，行为逐位相同）
`code=19842, 32 Warning(s)`。bench 镜像 `code=20066, 29 Warning(s)`。

Warning 分两类。**编译期零 C 告警** —— `grep -cE 'warning C' <日志>`
必须是 0，**所有 profile 都成立**。剩下的全是链接器级别的、非致命：

| profile | L16（未调用段） | L30（向量槽重叠） | 合计 |
| --- | --- | --- | --- |
| production | 38 | 5 | 43 |
| service | 27 | 5 | 32 |
| bench | 24 | 5 | 29 |

production 的 L16 比 service 多，是因为它把 `debug_uart.c` 整块编译掉了，
于是 `escBootTraceMark/Length/Char`、`escBootReportText`、`bootPut` 全部
无人引用。service 那 27 条里有 1 条是 `escSerialFlushRx` —— 2026-10-04
应答式改造后 `escSerialBootReport()` 不再调它（不再需要「发之前清 ISP
垃圾」，而且它会把主机刚发来的一行命令吃掉），所以它变成了真的未调用。

⚠ 历史上这里记过一个「`ESC_DEBUG_UART_ENABLE=0` 会出 7~9 条 main.c 的
C138」的例外，**现在已经不存在了**：`ESC_BOOT_STEP` 与 `escResetDiagDump`
的关闭分支改成了 `do { } while (0)`（`((void)(x))` 报 C138、`((void)0)`
照样报、`((void)(x), (void)0)` 报 error C85，只有空语句块干净）。
代价是宏参数不再求值也不再做类型检查，现有调用点全是字面量。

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
| `CLOCK` | `48000000` | 默认 IRC48M；晶振板重编译时同步改回 40000000 |

⚠ 复制 target 块时**不能裸搜 `'    </Target>\n'`**：`<TargetOption>` 内部
有个 10 空格缩进的同名嵌套 `<Target>`（uVision 的 target 选择器），
子串匹配会命中它，把文件写坏。要用 `'\n    </Target>\n'` 锚定换行+缩进。

## Interrupt vectors

`INTVECTOR(0x0000)`：向量 *n* 落在 **程序基址 + 8n + 3**。厂商头
`stc8051u_32bit.h` 的标注可反证（`INT0_VECTOR 0 //0003H`、
`DMA_ADC_VECTOR 48 //0183H`，每个都等于 8n+3）。

**本工程全部向量落在 0..31 内，因此不需要任何汇编跳板**：

**只有 5 个 ISR**（2026-10-03 删掉了 P3.0/P3.1 软件 UART 的向量 16/19）：

| ISR | 外设 | 向量 | 地址 | 优先级 | 寄存器组 |
| --- | --- | --- | --- | --- | --- |
| `COM_TIMER_IRQHandler` | TMR0 换相定时 | 1 | `0xFF000B` | **3**（`PT0=1, PT0H=1`） | 0 |
| `CONTROL_UART_IRQHandler` | UART1 收发（KISS + 控制台） | 4 | `0xFF0023` | 2（`PS=0, PSH=1`） | 1 |
| `ADC_IRQHandler` | 电流/电压采样 | 5 | `0xFF002B` | 2（`PADC=1`，单 bit） | 1 |
| `TWENTY_KHZ_IRQHandler` | TMR4 20kHz 主循环 | 20 | `0xFF00A3` | **0（硬件固定）** | 2 |
| `CMP_IRQHandler` | BEMF 零交叉 | 21 | `0xFF00AB` | **3**（`PCMP=1, PCMPH=1`） | 2 |

⚠ **优先级位归属必须查手册 §13.3 查询次序表 + §13.4.3 优先级寄存器，
厂商头只给位地址不给归属：**

| 位 | 地址 | 属于 | **不是** |
| --- | --- | --- | --- |
| `PX4/PX4H` | `IP2^4 / IP2H^4` | **INT4**（向量 16） | ~~Timer4~~ |
| `PS3/PS3H` | `IP3^0 / IP3H^0` | **UART3**（向量 17） | ~~Timer3~~ |
| `PS4/PS4H` | `IP3^1 / IP3H^1` | **UART4**（向量 18） | ~~Timer4~~ |

**Timer2 / Timer3 / Timer4 / INT2 / INT3 根本没有优先级位，硬件固定 0 级。**
`peripherals.c` 的 `TMR4_Init()` 里那两行 `PX4 = 1; PX4H = 1;` 因此对 TMR4
**毫无作用**（它设的是 INT4，而 INT4 已不再使用）。TMR4 就是 0 级。

**换相链（CMP 3 级 + TMR0 3 级）在 20kHz 循环之上 —— 而且现在是硬件保证的。**
20kHz 循环只是累加计数器、1kHz 门控跑 PID、占空比换算，抖几微秒没后果；
而零交叉延迟直接是换相时刻的误差，换相间隔本身才 50µs。

⚠✅ **bank 2 上 CMP(3 级) 与 TMR4(0 级) 共用寄存器组是正确的，不要改。**
曾一度把它当成隐患并打算把 `TWENTY_KHZ_IRQHandler` 挪到 bank 3 —— **那个判断
是错的**：8051 在中断进入时把当前寄存器组压栈、返回时弹栈，Keil 的 `USING(n)`
还会额外生成一组 `PUSH`/`POP`。所以**嵌套中断之间共用寄存器组是安全的**，
被抢占者的 R0..R7 由硬件/序言保存、由 `RETI` 还原。8051 真正的经典坑是
**中断与主程序代码**共用一个组，那才会踩坏。

两条实测支持：
1. 板上 CMP(3 级) 与 TMR4(0 级) 一直共用 bank 2 在跑，20kHz 循环里的计数器
   输出正常（`RST` 行 `tenk=1000`、`st=10001` 都单调递增），电压/电芯数也正确。
2. 2026-10-03 那次「控制台一条命令都不回」的真正原因是 **INT4/TMR3 的优先级
   饥饿**（见坑 ②），与寄存器组无关 —— 改掉优先级归属的认知后现象才解释得通。

⚠ 反过来，**共用寄存器组的前提是「不同时开中断」**：同一个寄存器组在 ISR 里
调用了会开中断的函数（比如 `playInputTune()` 第一行就 `__disable_irq()`）
才是真的危险。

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
当前镜像落位随构建选项变化，**每次改代码后用
`grep -o 'FF[0-9A-F]*H' app/Listings/AM32_AI8051U.map | tail -1` 或直接量 hex
重新确认**，不要照抄历史数字。当前出厂 production 镜像落位约
`0xFF0000–0xFF51FA`（code=15600）；34KB 程序区用了 60%，余量约 13.5KB。
service 镜像 code=19842，落位 `0xFF0000–0xFF66EB`，用了 76%。
向量槽数量从 7 降到 5（INT4/TMR3 已删），所以 hex 里的洞变少了。

hex 里的空洞是**向量槽**：`INTVECTOR(0x0000)` 让向量 *n* 落在
`程序基址 + 8n + 3`，链接器给每个向量留 8 字节槽，`LJMP` 只写 3 字节，
剩下 5 字节不发记录。所以 `0x0003–0x000B`、`0x000E–0x0023` … 全是洞，
**不是镜像不连续**，不用管。

- 烧录接 **U4/U8**（P3.0/P3.1），**不要接 CN3**。CN3 是两颗 MCU 共享的
  飞控油门总线上电后跑的是固件不是 BSL。
- `-t 48000` 校准的是 **BSL 自己跑的那颗 IRC**，跟固件时钟源选择无关
  （默认就是 IRC48M）。
- 板子没有自动断电也没有复位键，必须手动断电上电。
- **不要传任何 `-o` 选项**：stcgal 会把芯片当前的「类保险丝」选项原样
  写回，不动 `clock_source` / `bsl_pindetect`。

## Bring-up LED notes (feature currently unavailable)

当前 checkout 未实现阶段信标、P3.0 心跳或 ISR timing probe；
`full-bringup` 只是 service 控制台别名，不要按下文旧步骤构建/烧录。
以下硬件引脚与历史验证说明仅作背景，不代表当前镜像具备该功能。

板上唯一的指示灯 LED1 接的是**比较器输出** P4.1（高电平点亮，见上文硬件要点），它
**不是心跳灯**：「灭」同时兼容「固件没跑」和「固件在跑、
比较器输出低」两种情况，**无法回答固件到底跑没跑**。

历史实现中 `ESC_BRINGUP_LED` 打开后：

| 脚 | 角色 |
| --- | --- |
| **P4.1**（LED） | 开机阶段信标，短闪次数 = 停在哪一步（`CMP_Init()` 被推迟到主循环前） |
| **P3.1** | 同一节奏，**给示波器看**（LED 只有两个状态，看不出长短） |
| **P3.0** | 主循环存活心跳，从 **20kHz 中断**分频出的 **8Hz 方波** |

打完信标再把 P4.1 交还比较器，恢复正常语义。

历史信标读法（当前没有对应镜像）：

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

旧版 `full-bringup` 诊断波形镜像（当前 profile 不再构建此能力）
`Program Size: data=24.1 edata+hdata=937 xdata=1173 const=2430 code=20075`，
落位 `0xFF0000–0xFF67DA`（34KB 程序区用了 76%），`0 Error(s), 33 Warning(s)`、
**编译期零 `warning C`**。⚠ 历史上「`ESC_DEBUG_UART_ENABLE=0` + LED」这个
组合出过一次 9 条 main.c 的 C138，2026-10-04 已用 `do { } while (0)` 消掉，
见上面 Build 段末尾那段说明。

⚠ 这一组合曾长期编不过：`stc8051u_it.c` 的 `TWENTY_KHZ_IRQHandler()` 里
`static volatile uint16_t hb_div = 0;` 原本写在 `debugUartTick()` **之后**，
而 C251 是严格 C89 —— 只要那个 `#if` 打开、声明就落在语句之后，报 error C25
（并连带把 `tenKhzRoutine` 的重定义带出来）。2026-10-03 已把 `hb_div` 的声明
提到所有语句之前。以后在这个函数里加东西，**声明一律放最前面**。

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

**② `PX4/PX4H` 属于 INT4，不属于 TMR4；`PS3/PS3H` 属于 UART3，不属于 TMR3。**
厂商头 `stc8051u_32bit.h:225/235` 只写 `sbit PX4 = IP2^4;`，**没写归属**。
归属要查手册 §13.3「中断向量地址及同级中断优先级中断查询次序表」和 §13.4.3
「中断优先级寄存器」：`PX4/PX4H` 是 INT4 的，`PS3/PS3H` 是 UART3 的，
`PS4/PS4H` 是 UART4 的；**Timer2/3/4、INT2/INT3 根本没有优先级位，
硬件固定 0 级**。之前给 TMR3 写 `PS3H=1; PS3=0;` 是改了一个根本没使能的
UART3；而 TMR3 本身是固定 0 级，与同样固定 0 级的 TMR4（20kHz 循环，占每
50µs 中的 27~55µs）**彼此无法抢占** —— 起始边沿会被压掉超过一个起始位
（52µs）。**TMR3 的饥饿没有任何寄存器位能修**，这就是 P3.0/P3.1 软件 UART
「发得出去、一条命令都不回」的全部原因，2026-10-03 已把调试控制台迁到
硬件 UART1。**写任何 `Px/PxH` 之前先在手册这两节里确认它属于哪个中断源。**

**③ 共用寄存器组的「嵌套中断」是安全的；不安全的是与主程序共用。**
8051 中断进入时硬件压栈当前寄存器组、返回时弹栈还原，Keil 的 `USING(n)` 还会
再生成一组 `PUSH`/`POP`，所以**两个嵌套中断共用一个组，被抢占者的寄存器不会丢**。
真正的经典坑是**中断与主程序代码**共用一组。
原先 ADC（2 级）/INT4（0 级）/TMR3（2 级）都在 bank 3 时的故障另有原因：
INT4 级别更低、**抢不到 ADC**，所以那次的根因不是寄存器组，而是坑 ② 的优先级
饥饿。**「共享寄存器组导致寄存器被踩烂」这个结论本身是错的，别再拿它当依据改代码。**
现在只有 5 个 ISR、4 个寄存器组，bank 3 空着（INT4/TMR3 已删）。
⚠ 真正要盯的是：ISR 里**不许调会开中断的函数**（上游 `playInputTune()` 第一行
就 `__disable_irq()`，这才是它安全的原因）。

**④ 二分镜像必须是目标镜像的真子集。**
连错三次：级别 2 漏喂看门狗（板子每 314ms 复位）、漏调 `loadEEpromSettings()`
（20kHz 循环读到未初始化的 `eepromBuffer`）—— 测的是脚手架，不是被测代码。
写二分镜像前先和真实启动序列逐行 diff。

以上四条已沉淀为 `.agents/skills/` 下的四个技能文件。

## 控制总线的口模式（2026-10-04 定案，三项缺一不可）

`CN3` = `CTRL_RX = U1.3 = P1.6`、`CTRL_TX = U1.4 = P1.7`。
TX 经 R2 33Ω 到总线、对端 RX 经 R1 100Ω 挂同一线、两片 MCU 的 TX 各经一颗
BAT54 二极管或。三根线缺一不可，全部在 `app/Mcu/8051u/Src/board_gpio.c` 的 `GPIO_Init()`：

```c
P1_MODE_IN_HIZ(GPIO_ModePin_6);      /* RX：高阻 */
P1_PULL_UP_DISABLE(GPIO_ModePin_6);
P1_PULL_DOWN_DISABLE(GPIO_ModePin_6);
P1_MODE_OUT_PP(GPIO_ModePin_7);      /* TX：推挽 */
P1_SPEED_HIGH(GPIO_ModePin_7);       /* P1SR = 0 才快速 */
P1_DRIVE_HIGH(GPIO_ModePin_7);       /* P1DR = 0 才强驱动 */
```

⚠⚠ **① 只把 P1M1/P1M0 改成推挽是不够的。** 手册 §13.1.5 / §13.1.6：
`P1SR`(0x7EFE21) 与 `P1DR`(0x7EFE29) 的**复位值都是 `1111,1111`**，而
**`0` 才是「快速翻转 / 增强驱动」**。全工程别处不写这两个寄存器，所以只改
方向位的话，口仍然停在 SPEED_LOW + DRIVE_MEDIUM —— 和准双向口同一个病根。

⚠ **② `P1SR`/`P1DR`/`P1PU`/`P1PD` 是 `0x7EFE..` 扩展 SFR**，
不开 `EAXFR` 会被硬件**静默丢弃且不报错**（带看门狗的诊断固件跑不起来那次
踩过）。此处依赖 `initAfterJump()` 已经 `P_SW2 = 0x80`。

⚠ **③ P1.6 用准双向口会给共享总线加一个约 4K 上拉到 5V**（手册 §13.3.1 /
§13.3.5），既加载总线、又要跨自己的弱上拉。SDK 的 `GPI_FLOATING_IN` 是
「高阻 + 上下拉全关」，`uart_bringup.c:126` 也是 `P3_MODE_IN_HIZ`。

**症状对照**：口模式不对时，**发送**波形高电平抬不起来，主机看到
`0x3F 0xFF` 这类非法位模式（`0xFF` = 全 mark，连起始位沿都没认出来；
`0x3F` = `?` 且停止位为 0）—— **和「波特率不对」的假象几乎一样，但根因
完全不同**，别去查波特率。判据是示波器量 P1.7 焊盘的空闲高电平是否接近 VCC。

**核对办法**：`peripherals.lst` 是**纯源码回显、不含汇编**，验证只能扫 hex：

```bash
python3 - <<'PY'
raw=open('app/Objects/AM32_AI8051U.hex').read(); b=bytearray()
for line in raw.splitlines():
    if not line.startswith(':'): continue
    n=int(line[1:3],16); t=int(line[7:9],16); d=line[9:9+2*n]
    if t: continue
    for i in range(n): b.append(int(d[2*i:2+2*i],16))
print(" ".join(f"{x:02X}" for x in b[0x2318:0x2360]))   # 期望看到 43 91 40 / 53 92 BF
                                                        # / 53 91 7F / 43 92 80
                                                        # 以及 2 次 54 BF + 2 次 54 7F
PY
```

`P1M1`/`P1M0` 是直接 SFR（`0x91`/`0x92`），编码是 `53 91 xx` / `43 92 xx`；
扩展 SFR 走**通用指针寄存器**（`7E`/`7A` 装地址、`54`/`44` 做掩码、`F0` 写出），
**不是 `MOV DPTR,#imm`**，所以别用搜 DPTR 立即数来验证。

## 上电自检报告（**2026-10-04 起不再自动发出**）

`main()` 在 `loadEEpromSettings()` 之后调一次 `escSerialBootReport()`。
它现在**只填 RAM 缓冲**，主机用 `@1 report` 来取：

```text
AM32-AI8051U node=1 clk=IRC48MHz pw=0 nf=0 fw=2.21 ep=00
# no-signal = no KISS frame on CN3 yet
```

`node` 节点号 / `clk` 时钟源 / `nf` nFAULT 实时电平 / `ep` 本机那路 eRPM。

存在的理由：本工程没有 bootloader，板子上也没有状态脚，烧完一片空白板子
之后「什么都没发生」至少有五种可能 —— 没烧进去 / BSL 卡在 USB 下载模式 /
晶振没起振 / nFAULT 上电即低 / 总线收不到帧。这一行把后三种一次分开。

⚠⚠ **以前它是开机几毫秒内无条件发到 CN3 的，两颗 MCU 一起发就叠加成
乱码** —— 也就是说它想证明的事情被自己的发送方式毁掉了。现在 `@1 report`
带 `@n` 点名，拿到的是**这一片**的答案，不可能被另一片污染。
配套的「1 是不是烧进去了」现在靠 `@1 ping` 有没有 `PONG` 回答。

## 调试控制台（与飞控 KISS 共用 UART1）—— **应答式**

⚠⚠⚠ **控制台只在 service 镜像及其 bench/full-bringup 别名里存在。
bench/full-bringup 当前与 service 能力相同，不包含 motor-test、LED beacon 或 timing probe。
出厂 production 镜像没有它**（`ESC_DEBUG_UART_ENABLE=0`）。往 production
镜像的控制总线上发 `@1 ping` 会得到**完全静默**，这**不是**串口坏了。

参数 **115200 8N1**，与 KISS 帧完全一致。USB-UART 接
**CN3（P1.6 RX / P1.7 TX）**。

```bash
# 要用控制台，先构建 service 镜像（脚本会自动恢复 production 并重建出厂镜像）
tools/build-profile.sh service
APP_HEX=app/Objects/service/AM32_AI8051U_service.hex tools/flash-app.sh   # U1
```

⚠ **判断固件是否活着**：当前 checkout 没有阶段信标镜像；`full-bringup`
只是 service console alias，不能用于短闪或 P3.0 心跳诊断。

⚠⚠⚠ **2026-10-04：改成严格应答式 —— 固件在没收到请求时不发一个字节。**

### 为什么

CN3 上**两颗 MCU 的 RX 并联**，TX 各自经 BAT54 二极管或到同一根线。
两片都在发 → 两路信号叠加 → 主机收到 `0x3F 0xFF …` 这类非法位模式，
什么都读不出来。`@<n>` 前缀只解决了「回话」方向；**主动发言**仍然会撞。

### 被取消的主动发言（全部清单）

| 原来在哪 | 内容 | 原来频率 |
| --- | --- | --- |
| `debug_uart.c` 的 `debugUartService()` | 1 Hz 信标 `AM32-AI8051U node=…` | 每秒 |
| `main.c`（两处） | `AM32 debug UART ready` | 每次上电 |
| `main.c` | `RSTCAUSE wdt=<0|1>` | 每次上电 |
| `main.c` 的 `ESC_BOOT_STEP('2'..'8')` | 启动轨迹单字符 | 每次上电 |
| `esc_serial.c` 的 `escSerialBootReport()` | 上电自检报告 | 每次上电 |
| `main.c` 的 `escResetDiagDump()` | `RST <reason> …` | **无飞控时每 ~1.8 秒** |

现在全工程「固件发出字节」只剩 `debugUartPoll()` 一条路径，
而它只在真的收到一行命令时才走到发送分支。

### 改成了什么：存 RAM 等主机来问

| 命令 | 返回 |
| --- | --- |
| `@1 ping` | `HS …` + `PONG node=1 fw=2.21 clk=48M nf=0 armed=0 run=0 v=2550 zc=0 ok=0 boot=0 tele=0` |
| `@1 report` | `HS …` + 上电自检行 + `trace=2345678` |
| `@1 status` | 原有字段 + `trace=` + `rst=` |

- **`trace=`** 是启动轨迹，长度固定 7 字符，没走到的步骤补 `.`：
  `2345678` = 走完了；`2345..` = 停在 `playStartupTune()` 之前。
- **`rst=`** 是**上一次软复位**的记录（`ESC_RESET_DIAG_ENABLE` 门控）：
  `rst=1 armed-timeout st=10001 armed=1 cell=6 vin=2550 tenk=100`。
  `rst=0` = 本次上电还没触发过软复位，后面那些字段不打印。
- **`boot=`** 是复位原因：0 = 软件复位（SWRST，即信号超时那条路），
  1 = 上电或看门狗。它顶替了删掉的 `RSTCAUSE wdt=`。
- **`tele=`** 是 `telemetry_on_interval`。**这是唯一还可能主动发言的开关**
  （上游遥测机制，本次没碰）。出厂值 0 → 永远不发；非 0 → 主循环会
  周期性无条件发 10 字节遥测帧，两颗同时发就叠加。做成可观测字段，
  就是为了上板前一眼看出「这条唯一的主动发言路径是否被打开」。

### ⚠⚠⚠ 存 RAM 的位置必须是绝对地址（C251 的坑，最容易再犯一次）

**Keil C251 的启动代码在每次启动时把 EDATA / XDATA / HDATA 全清一遍** ——
不只是上电复位，**软复位、看门狗复位一样清**。厂商启动文件
`C251/LIB/START251.A51` 的 `STARTUP1:`（第 187-220 行）无条件执行：

```asm
IF EDATALEN <> 0
    MOV  WR8,#EDATALEN - 1 / CLR A
EDATALOOP: MOV @WR8,R11            ; 清 EDATA[0 .. EDATALEN-1]
IF XDATALEN <> 0
    MOV  DPTR,#WORD0 XDATASTART
XDATALOOP: MOVX @DPTR,A             ; 清 XDATA[XDATASTART .. +XDATALEN)
IF HDATALEN <> 0
HDATALOOP: MOV @DR12,R11           ; 清 HDATA[HDATASTART .. +HDATALEN)
```

所以**任何由链接器分配的对象**（`static` / 全局 / `xdata` / `edata`）在
`main()` 第一条语句之前就已经是 0 了。`esc_reset_diag_t` 和
`esc_boot_trace[]` 恰恰要**跨软复位**存活，用普通变量必然失效。

现行做法 —— **绝对地址 + 指针 cast**：

| 用途 | 地址 | 状态 |
| --- | --- | --- |
| `esc_reset_diag_t` | XDATA `0x7000` | 跨软复位存活 |
| `esc_boot_trace[]` + 长度 | XDATA `0x7040` / `0x7060` | 跨软复位存活 |
| `boot_report[128]` | 链接器分配 | 不需要跨复位，每次上电重填 |

⚠ **C251 不支持 `__at`**：试过 `diag_t xdata __at (0x7000)`，报
`error C77: invalid or conflicting memory space` + `C25 syntax error`；
`at 0x7000` 与 `#pragma absolute_addressing` 同样不通。指针 cast 是
唯一可行写法，实测 0 error 0 warning。

⚠ **C251 不允许对指针 cast 的结果直接取下标**：
`((char xdata *)0x7040)[i] = c;` 报
`error C71: subscript requires array or non-void pointer type`。
必须先落进一个指针变量：`char xdata *trace = ESC_BOOT_TRACE_BUF;`。

⚠ **宏名不要叫 `ESC_BOOT_TRACE`** —— `targets.h` 里那个名字已经是开关
（0/1），重定义报 `warning C317: attempt to redefine macro`。

**这套绝对地址已经被反汇编核对过**（`app/Objects/AM32_AI8051U.hex`）：

- `MOV DPTR,#0x7000`（opcode `90 70 00`）出现在 `escResetDiagDump` 里，
  紧跟 `F0`（`MOVX @DPTR,A`）—— 地址正确。
- `MOV DPTR,#0x7040`（`90 70 40`）出现在轨迹访问处。
- `MOV DPXL,#01`（`75 84 01`，DPXL 在 SFR `0x84`）在**整个映像里只出现
  一次**，位于 hex 偏移 `0x45FD`（= 入口 `02 45 FD` 的 LJMP 目标，
  即 `STARTUP1`）。也就是说 **DPXL 只在启动时被设成 1，之后再没被写过**，
  于是 `DPTR=0x7000` 落在绝对地址 `0x10000+0x7000 = 0x17000`。

**0x17000 安全吗**：XRAM 是 `XRAM(0x10000-0x17FFF)`（32KB），
`0x17000` 在里面；链接器只用到 `0x495`（见 `.map` 的
`010495H  FEFFFFH  FDF6EBH **GAP**`），离 0x7000 差 29KB。
**改地址或加变量后必须重新核对**：

```bash
grep -E 'XDATA ' app/Listings/AM32_AI8051U.map | tail -6
```

⚠ **验证「软复位保不保留 XRAM」怎么做**：`@1 status` 的 `rst=` 就是判据。
让板子无飞控空转（会每 ~1.8 秒软复位一次），发一次 `@1 status`，
若看到 `rst=1 armed-timeout …` 就说明 0x17000 跨软复位存活；
一直 `rst=0` 则说明芯片连 XRAM 一起清了 —— **那时不要改用 Flash**
（每 1.8 秒擦写一页，几天就把 flash 写废），改成「不依赖跨复位」：
判据改用 `WDT_FLAG`（`escResetCauseWdtFlag()`，硬件寄存器，跨复位有效）
加上 `boot=`。`magic` 字段是必需的：断电上电时这块 RAM 是随机的，
只靠 `valid` 一个字节区分不了「上次的记录」和「随机数」。

⚠⚠ 2026-10-03：控制台从 P3.0/P3.1 的软件 UART 迁到了 UART1。**
P3.0/P3.1 现在**完全交还给 ISP**，固件不再把它们配成输出 —— 也就是说
**U4/U8 上什么都不用接**。迁移理由见上面「这里踩过的坑 ②」：
软件 UART 的 INT4 + TMR3 都是硬件固定 0 级，与同样固定 0 级的 20kHz 循环
无法互相抢占，起始边沿会被压掉超过一个起始位，**无寄存器位可修**。

### 单线双协议怎么分流

| 方向 | 协议 | 判据 |
| --- | --- | --- |
| 飞控 → 电调 | KISS ESC 帧（9 字节，帧头 `0x0F`） | 帧头恒为 `0x0F` |
| 主机 → 电调 | ASCII 命令行（`0x20..0x7E` + CR/LF） | 可打印 ASCII |

`0x0F` 是 ASCII 的 SI 控制字符，**主机敲的命令里不会出现**，而可打印 ASCII
也**不可能是 KISS 帧头** —— 两者字符集不相交，分流无损。分流点在
`app/Src/esc_serial.c` 的 `escSerialPoll()`：处于「等帧头」状态下遇到可打印
ASCII 就转交 `debugUartPushRx()`，遇到其它字节才 `esc_serial_resyncs++`。

⚠ 真混进一帧 ASCII 也不致命：KISS 状态机处在 PAYLOAD 时会把它当帧内容，
csum / CRC8 必然失败、整帧丢掉，下一个 `0x0F` 重新同步。最坏是**丢一帧
油门**，不是解析出乱七八糟的值。

⚠ **可打印 ASCII 不计入 `esc_serial_resyncs`**，因为那个计数器的语义是
「飞控那边来的东西对不上」，混进主机敲的字符会让它彻底没法用。

### 发送侧：TX 环 + REN 回环抑制窗口

`uart.c` 里 UART1 的发送是 **64 字节 TX 环 + TI 中断排空**，非阻塞；
`escSerialWrite()` / `debugUartWriteByte()` 共用同一个状态机。

- 突发开始：`REN = 0`，杜绝回环（TX 经 R2 33Ω 到 CN3，对端 RX 经 R1 100Ω
  挂同一线，自收约 2.5V，远高于门限）。
- 环排空：在 TI 中断里 `halDelayUs(100)`（11 位 @115200 ≈ 95µs）等一个字节
  时间 → 丢掉残留 → `REN = 1`。
- ⚠ **代价：REN 关着的那段时间 KISS 帧整帧丢失。** 一条 37 字符信标
  ≈ 3.2ms ≈ 4 帧；`status` 应答近 80 字节 ≈ 7ms ≈ 8 帧。这是可接受的取舍，
  但**恢复正常接收的正确方式是「突发边界开关 REN + 发完清 RX」这条软件
  回环抑制**，绝不是把 REN 长期关掉 —— 后者会让飞控彻底失联并触发上游的
  `signaltimeout` 复位。
- ⚠ 边界上还有一个小缺口：RI 与 TI 在同一个 ISR 里同时置位时，清空会把刚
  存进去的那一个字节一起丢掉。KISS 侧下一个 `0x0F` 会重新同步；控制台侧
  表现为握手里偶尔少一个字符，重发即可。

⚠ 写 SBUF 之前**必须先清 TI**（清 TI → 写 SBUF → 等 TI）。反写在临界区里
kick 时会进一次「假完成」ISR，把 `tx_busy` 提前清掉并往正在移位的 SBUF 里
再塞一个字节，线上就变成重叠的帧。见 `.agents/skills/8051-uart-send-order/SKILL.md`。

### 两颗 MCU 同线：必须加节点寻址

**CN3 上两颗 MCU 的 RX 是并联的**，主机发一行命令两片都收到、都回话，而 TX
各自经 BAT54 二极管或到同一根线 —— **两路信号在线上叠加**，物理波形既不是
字节 1 的也不是字节 2 的，主机一行也读不出来。

⚠⚠ 2026-10-04 之后，**常态的主动发言已经全部取消**（应答式），所以
「不带 `@` 发一条命令」造成的叠加是现在**唯一**的撞车来源。台架读 console
务必带 `@n`。

两层解法，**分工不同、别混用**：

| 写法 | 作用范围 | 持久 | 回执 |
| --- | --- | --- | --- |
| `@1 status` | **只这一条命令**在 node=1 上执行 | 否 | 只有 node=1 回 |
| `@1`（单独一行） | node=1 成为总线上**唯一主动发言者** | **是（Flash）** | `OK console=1 saved` |
| `@*` 或 `@0` | 解除独占 | 是 | **无回执** |

- **不带 `@` = 广播 = 旧行为**，单片台架最方便，但两片会同时回话。
- ⚠ **独占（console latch）在默认镜像下现在没有可见效果** —— 常态主动发言
  已经没有了，它只掐**遥测**（`telemetry_on_interval` 非 0 时）。
  别把「固件安静」误判成「被 latch 掐了」，那是应答式本身。
  `@1` 之后仍然可以用 `@2 status` 去问另一片 —— latch 不管命令寻址。
- `@*` 不产生回执是因为**两颗都会执行、都回话就又撞了**。
- 写给别人的命令**必须完全静默**（连 `HS` 握手都不发）—— 回一句 `ERR` 就等于
  又制造一次叠加。

⚠ **独占状态存在 Flash**（`runtime_config.c` 的 record byte 5），因为无飞控时
板子每 1.8 秒软复位一次，RAM 里的状态扛不住 —— 而且 C251 的启动代码本来
就会清空 RAM（见上面「存 RAM 的位置必须是绝对地址」）。

⚠ byte 5 原本就在「5..7 reserved」里，而 CRC16 覆盖 bytes 0..7，所以
**没有改 `RECORD_LEN`、也没有改 `VERSION`**。旧记录读出来 byte5 = `0xFF`
会被归一化成 `0`（广播 = 旧行为），**向后兼容、不需要迁移或擦写页面**。
`tools/verify-runtime-config.py` 会把这条契约锁住。

service console 推荐流程：

```text
@1 ping            双向都通？
@1 report          上电自检行 + trace=
@1 status          实时状态 + trace= + rst=
@2 status          想看另一片时，显式寻址（不会叠加）
```

### 自检：`ping` 与握手（**应答式：不发命令就没有任何输出**）

主机发 `@1 ping`，固件先无条件回一条握手，再回 `PONG`：

```text
HS node=1 fw=2.21 clk=48M rx=4 echo=ping
PONG node=1 fw=2.21 clk=48M nf=0 armed=0 run=0 v=2550 zc=0 ok=0 boot=0 tele=0
```

这两条同时证明两个方向：`rx=`/`echo=` 说明 P1.6 收到且回显一致，
`node=/fw=/clk=` 说明 P1.7 确实在驱动。

⚠ **只听不发的阶段现在是「必然静默」，那是正常的、不是故障** ——
应答式固件在没收到请求时不发一个字节。

一键自检：

```bash
python3 tools/debug-uart-smoke.py /dev/ttyACM0           # 发 @1 ping，期望 PONG
python3 tools/debug-uart-smoke.py /dev/ttyACM0 --sweep   # 排波特率
```

| 现象 | 结论 |
| --- | --- |
| 第 1 步静默、第 2 步有 `PONG` | **正常**，双向都通 |
| 完全没回音 | 接收方向不通：查 P1.6 接线（RX 经 R1 100Ω 到 CN3.2）/ RX-TX 接反 / GND 没共地；也可能固件没跑、波特率错、探针 VCOM 没接到 P1.7、晶振没起振 |
| 只有 `HS`、没有 `PONG` | 命令收到了但没匹配上，检查命令拼写（`ping` 必须正好 4 个字符） |
| `trace=2345678` | 启动轨迹走完了 |
| `trace=2345..` | 卡在 `playStartupTune()` 之前 |
| `rst=1 armed-timeout …` | 上一次软复位的记录（说明 XRAM 跨软复位保留） |
| `rst=0` 但板子明显在周期性重启 | XRAM 没跨软复位保留 → 见上面「验证软复位」那条 |

⚠⚠ **不要发不带 `@` 前缀的命令去读 console**：主机发一行，两片都回话，
而 TX 经 BAT54 二极管或，两路信号叠成不可解析的波形。带 `@1` 就只有
node=1 回话。台架上要读 console 输出，**一次只接一颗板子**。

⚠ T0/T1/T2/T4 分别归换相、换相间隔、UART1 波特率和 20kHz 主循环使用。
**TMR3 与 INT4 现在完全空闲** —— 2026-10-03 起没有任何代码碰它们
（`main.h` 的 `TMR3_VALUE()` / `TMR3_SET()` 是历史遗留的通用宏，无人调用）。

⚠ 2026-10-04：20kHz 中断里那个 `debugUartTick()` 也删了，所以中断里
**再没有任何调试口的动作**，换相链与诊断彻底解耦。

service 镜像可发送：

```text
?  ping  report  status
```

`status` 返回节点号、armed/running、电压、过零计数、UART1 合法 KISS 帧数，
外加 `trace=`（启动轨迹）与 `rst=`（上次软复位记录）。

控制台工具：

```bash
python3 tools/debug-uart-console.py /dev/ttyUSB0
```

当前 bench profile 只是 service console alias，不含运行期参数或电机台架能力。
当前 full-bringup profile 只是 service console alias，不含信标或 timing probe。

⚠ **出厂默认镜像是 production，没有调试控制台**
（`ESC_DEBUG_UART_ENABLE=0` / `ESC_BRINGUP_LED=0`）。要 P1.6/P1.7 控制台就得
显式构建 service 镜像（`tools/build-profile.sh service`）；纯串口通路排查用
`tools/build-uart-bringup.sh`。当前仓库没有可用于台架固定占空比/电机测试的镜像，
不要把 `tools/build-bench.sh` 当作该功能入口。
这些 helper 都只**临时**改 `app/Inc/esc_image_profile.h` 里的 profile 选择器，
结束时恢复成 production 并重建出厂镜像，所以默认烧录路径上永远是出厂固件。

⚠ 2026-10-03 之后**再没有冲突**：调试控制台不再占用 P3.0/P3.1，
`targets.h` 里那条 `#if ESC_DEBUG_UART_ENABLE && ESC_BRINGUP_LED → #error`
的理由只剩「ESC_BRINGUP_LED 把 P3.0/P3.1 配成推挽输出」这一条，与控制台无关。

## 串口不通时的第一件事：跑硬件 UART 自检镜像

⚠⚠ **2026-10-03：软件 UART 已经不存在了**（INT4/TMR3 都是硬件固定 0 级，
无寄存器位可修，见「这里踩过的坑 ②」）。带控制台的镜像（service / bench）
走硬件 UART1，所以「主机收不到」只剩三个可疑点：波特率 / P1.6、P1.7 接线 /
`TMR2` 波特率发生器没跑。

⚠ 先确认你烧的是带控制台的镜像：出厂 production 镜像**本来就没有控制台**，
裸烧 production 再等 `@1 ping` 的应答是白等。

这个镜像仍然是**唯一**能把「UART1 外设本身坏没坏」和「正常固件里别的模块
踩了它」分开的对照组，所以保留：

**专用镜像一次性全部绕开**：把 UART1 用 `S1_S = 0b00` 切回**原生 P3.0/P3.1**
（飞控镜像设的是 `0b10` → P1.6/P1.7，波特率发生器仍是 TMR2，同一条公式），
收发全轮询、不开任何中断、不初始化 PWM/ADC/比较器/换相定时器。

SDK 引脚表（`zf_driver_uart.h` 的 `uart_pin_enum`）证实**只有 UART1** 能落在
P3.0/P3.1 上；UART2/3/4 分别在 P1.2/P1.3、P0.0/P0.1、P0.2/P0.3。

```bash
tools/build-uart-bringup.sh
APP_HEX=app/Objects/uart-bringup/AM32_AI8051U_uart-bringup.hex   tools/flash-app.sh   # U1
APP_HEX=app/Objects/uart-bringup/AM32_AI8051U_b_uart-bringup.hex tools/flash-app.sh   # U5
python3 tools/debug-uart-smoke.py /dev/ttyACM0
```

上电先来一行、之后每秒一行、收到字符回一行：

```text
AM32-AI8051U uart=HW1 pins=P3.0/P3.1 baud=19200
AM32-AI8051U fw=2.21 uart=HW1 P3.0/P3.1
RX a
```

⚠ 该镜像**不能飞、不能解锁、不能转电机**，也收不到 KISS 油门帧
（UART1 已被挪到 P3.0/P3.1，不再是 P1.6/P1.7）。**它也完全不碰调试控制台** ——
`uart_bringup.c` 自带一套全轮询收发，绝不调 `debug_uart.c` 的函数
（那些函数转发给 `uart.c` 的 UART1，会被 `S1_S = 0b00` 挪到另一组脚上、
波特率还是 115200，调过去只会「发得出去但主机在 P3.1 上什么都收不到」）。
验完换回出厂镜像。
`build-uart-bringup.sh` 结束会把 profile 选择器恢复成
**production**（`ESC_IMAGE_PROFILE_PRODUCTION`）并重建出厂镜像，
`python3 tools/verify-image-profile.py` 可随时确认当前状态。

## 串口油门

节流唯一来源是控制总线，**收 FC→ESC 方向 9 字节广播帧**：
`0x0F` / eRPM×4 / `throttle`(0..255) / `counter` / `throttle^counter` / CRC8。
两颗 MCU 各取各的 eRPM 字节，不抢油门。逐字节定义见设计书 §5b。

⚠ 上游 `Src/kiss_telemetry.c` 是**发送**方向，字段与收帧完全不同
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
   - 1T 模式确认开着（`AUXR`/`T4T3M` 的 x12 位全置 1）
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
6. **`nFAULT` 上电即低** → 只做瞬时保护（关断+解 armed，回高自恢复），串口与主循环不受影响（2026-10-09 整改，旧“锁死”语义已废止）。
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

⚠ 台架验证判据（2026-10-04 改）：烧 **service** 镜像
（`tools/build-profile.sh service`；出厂 production 镜像没有控制台），
**不要只听** —— 应答式固件不主动发言，只听永远是静默。改成**反复发命令**：

```bash
python3 - <<'PY'
import serial, time
s = serial.Serial('/dev/ttyACM0', 115200, timeout=0.5)
for i in range(20):                       # 约 20 × 2.5s = 50s，覆盖多个复位周期
    s.write(b'@1 status\r\n'); s.flush()
    print(s.readline().decode('ascii','replace').strip())
    time.sleep(2.5)
PY
```

若 `rst=` 在 0 和 1 之间反复变化、`reason` 是 `idle-timeout` /
`armed-timeout`，说明信号超时在触发软件复位 —— 这是**上游设计的行为**，
不是 bug。`boot=0` 同时印证那是 SWRST 而不是看门狗。
接上飞控发 KISS 帧后不再触发（`rst` 会一直是 0，因为再不复位）。
