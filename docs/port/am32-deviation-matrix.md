# AM32 2.21 移植偏离矩阵（行为判定）

- 参考来源（只读，不改动）：
  - `docs/ref/AM32/Src/main.c`（2424 行）、`docs/ref/AM32/Src/signal.c`、
    `docs/ref/AM32/Src/sounds.c`、`docs/ref/AM32/Src/functions.c`、
    `docs/ref/AM32/Src/DroneCAN/DroneCAN.c:341-347`（默认参数）、
    `docs/ref/AM32/Mcu/g431/Src/phaseouts.c`（换相语义）、
    `docs/ref/AM32/Inc/common.h`（`fastPID`）。
  - `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/`（AI8051U 寄存器落法）。
  - 设计书 `docs/superpowers/specs/2026-10-06-seekfree-am32-dual-esc-design.md`。
- 与 `docs/port/am32-function-matrix.md` 的分工：那份是“函数存在性”对照
  （符号在不在、有没有被门禁钉住）；本矩阵是“行为是否一致”的判定。
  分类只有三档：**完全一致** / **片级适配**（寄存器、类型宽度、时基换算，
  算法与判据不变）/ **明确行为变化**（判据、时序或功能与上游不同，
  必须写清理由和残留风险）。
- 契约：电机控制逻辑逐字移植。凡标“明确行为变化”且理由是
  “硬件没有 / 串口替代 / AI8051U 结构差异”的，不为“看起来一致”而改；
  只修真正违反契约且风险高的行为。本次审计结论：**无新增代码修复**
  （除 N1 一行无风险的显式配置），残留风险见 §13。

## N. nFAULT 电气配置审计（2026-10-11，任务 A 记录）

| # | 检查项 | 结论 |
|---|---|---|
| N1 | P3.3 口模式 | 高阻输入（`P3M1\|=0x08, P3M0&=~0x08`）+ 施密特开（`P3NCS`）+ 数字缓冲开（`P3IE`）+ **内部上拉关（`P3PU`）** + 内部下拉关（`P3PD`）。上拉关是本次补的显式行（`board_gpio.c`），之前只关了下拉；复位值虽已是关，但契约要求“两个都关”，显式写出不依赖复位值。P3SR/P3DR 只影响输出，对输入脚无意义。 |
| N2 | 输出路径 | 无。`DRIVER_FAULT_PIN (P33)` 全工程只有读（`board_protection.c:69` 一处）；`grep P33\s*=` 零命中；无推挽/开漏输出配置。 |
| N3 | `board_clock.c` 整口清零 | 安全：显式跳过 P3（`board_clock.c:100-104` 注释），P0/P1/P2/P4-P7 才清零，避免 P3.5（ENABLE）被拉回准双向弱上拉=高而误开驱动器。 |
| N4 | 只读性 | `driverFaultPresent()` 纯读（无锁存、无动作、不停机）。调用方（`main.c`、`signal.c`、`sounds.c`、`board_init.c`、`esc_serial.c`）只读返回值做瞬时保护或状态上报。**不恢复锁存语义**（2026-10-09 整改：锁存曾把串口闷死）。 |
| N5 | 硬件事实 | nFAULT = DRV8320 开漏 + **R16 10k 上拉到 5V**（唯一上拉源）；ENABLE = P3.5 经 **R17 10k 下拉到 GND**，复位瞬间硬件关断。记录位置：`targets.h` 注释（已修正“锁死”过期说法）、`netlist-pin-map.md` 第 10 行（已修正“latched shutdown”过期说法）。 |

## 1. 输入注入与 1000..2000 语义

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| `signal.c:49-116 computeServoInput`：舵机脉宽→`servorawinput`（47..2047，≤48→0）+ `max_servo_deviation=250`  slew 限幅 + 零位标定；`transfercomplete` 清 `signaltimeout`，`zero_input_count` 在零 `adjusted_input` 时递增（`signal.c:175-177`） | `esc_serial.c:finishThrottleFrame`：11 字节六槽帧校验通过后，使用 `slot[ESC_NODE_ADDRESS-1]` 的 0..255 值映射到 1000..2000µs（公共 `throttle` 固定为 0，仅用于 XOR/CRC），经 `signalSetInput()`（钳位 1000..2000，`signal.c:6-21`）写入 `newinput` 并清 `signaltimeout`；`setInput()` 非双向分支用舵机阈值（`low*2+750/high*2+1750`，对标上游 `main.c:675-676`）把 1000..2000 换算成 47..2047（`main.c:461-470`） | 片级适配（输入源）+ 明确行为变化（无 slew/标定） | `newinput` 保持 1000..2000µs 语义，非法帧不碰 `newinput`/`signaltimeout`。slew 限幅缺失的理由：串口 throttle 是干净数字量，没有舵机脉宽抖动需要平滑；允许保留。标定（`disable_stick_calibration` 默认 0 但无标定实现）缺失：串口无模拟零位可标，允许保留。 |

## 2. arming / zero_input_count

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| `main.c:1360-1402`：`!armed → cell_count==0 → inputSet → adjusted==0` 时 `armed_timeout_count++`，超 `LOOP_FREQUENCY_HZ`（1s）且 `zero_input_count>30` 则 `armed=1`；非零油门清零（`1398-1400`）；`zero_input_count` 在输入回调里增减（`signal.c:175-180`） | `main.c:557-598`：同三层门（`!armed/inputSet/adjusted==0`）+ 同 1s/`>30` 判据；`zero_input_count` 改在每控制周期递增（无逐帧回调，等价），非零分支清零 | 完全一致（判据）+ 片级适配（计数位置：逐帧回调→每周期） | 解锁语义逐字保留。`rc_car_reverse=0` 清除（上游 `1390-1392` 的 `!servoPwm && !dshot` 分支）保留。 |

## 3. playStartupTune / playInputTune 时机

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| `main.c:1893` 上电调 `playStartupTune()`（三音 prescale 55/40/25 × 200ms，相位 3/5/6；若 `tune[0]!=0xFF` 则播 BlueJay 自定义曲）；`tenKhzRoutine` 解锁成功处**在中断上下文直接**调 `playInputTune()`（`1379/1387`，阻塞 ~300ms + 内部 `__disable_irq`） | 上电窗口 `playStartupTuneWithPowerStageWindow()`（`sounds.c:75-90`）：nFAULT 高才临时使能 DRV + 同三音时序（段间静音保持 ENABLE，不断电重上电）+ 播完 allOff 关 ENABLE；解锁蜂鸣只置 `input_tune_pending`（次数语义=上游电芯数连播），production 主循环在 `escSerialPoll()` 后消费执行（`main.c:849-857`） | 明确行为变化（两处，均为保护性） | (a) 上电窗口：production 默认功率级关闭时固定三音物理静默但语义正确；nFAULT 低跳过。允许。(b) 解锁蜂鸣移出 ISR：TMR4 是硬件固定 0 级最低中断，ISR 里阻塞 300ms 会卡死换相链与串口（已实测挂死），必须递延。上游在 ARM 上能扛是因为中断优先级结构不同。允许，不改。 |
| BlueJay 自定义曲（`tune[0..]`） | 无实现，固定三音 | 明确行为变化 | 本移植 `tune[128]` 全零（§11），按上游分支会走 BlueJay 空曲=静默；固定三音保留了“上电可听反馈”。编译期参数契约内，允许。 |
| 各 tune 尾 `signaltimeout=0` | `tone()` 不清 | 片级适配 | 本移植 `signalTimeoutTick()` 只在 `signal_seen` 时递增，无信号时计时器本来就不走；等价，允许。 |

## 4. startMotor 非阻塞 DRV 唤醒

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| `main.c:975-984`：`running==0` 时立即 `commutate()` + `running=1` + 使能比较器 | `main.c:340-394`：`startMotor()` 只做门控（nFAULT/功率级）并置 `motor_start_pending` + 40 tick（20kHz×40=2ms）等待；`motorStartTick()` 在 ENABLE 稳定后才 `commutate()` + `running=1` | 明确行为变化 | DRV8320 tWAKE 最大 1ms，同一 ISR tick 内 ENABLE 拉高即给 PWM 会触发 CPUV/GDF。等待期间 `running` 仍为 0，主循环不输出占空比。硬件必需，允许。 |

## 5. commutate / old_routine / polling / BEMF

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| `commutate (871-911)`：step 回绕置 `desync_check=1`；`__disable_irq + comStep + changeCompInput()`；`average_interval>changeover+500 → old_routine=1` | `main.c:278-303`：回绕**不置** `desync_check`（无失步检测机理，注释已声明残留风险）；其余同；用 `commutation_interval` 代 `average_interval`（本移植无 6 步平均数组） | 片级适配 + 明确行为变化（失步检测缺失） | 失步检测缺失是真缺口（§13 R1），但补一个无验证的检测器风险更高；不修，记录。`changeCompInput(phase)` 显式传参 vs 上游读全局 step：等价，适配。 |
| `PeriodElapsedCallback (919-936)` | `main.c:305-317`：数学逐字（`>>1` 平均、advance、`waitTime`、零交叉计数），TMR0 宏替换 | 完全一致（算法）+ 片级适配（寄存器） | — |
| `interruptRoutine (943-973)`：滤波失配直接 `return`（比较器中断保持使能，由外设重触发） | `main.c:319-338`：滤波失配先 `enableCompInterrupts()` 再 `return` | 片级适配 | 本移植 `CMP_IRQHandler` 先 `maskPhaseInterrupts()` 再调（`stc8051u_it.c:86-88`），早退必须重武装同一预期沿，否则丢边。ISR 结构差异所致，允许。 |
| `getBemfState (833-869)`：`bad_count>bad_count_threshold`（=CPU/24，上游 G431 即 ~7） | `main.c:265-276`：阈值固定 3（`(48/24=2)` 量级） | 片级适配 | 时钟换算后的同量级固定值，允许。极性取反（`!getCompOutputLevel()`）与上游一致。 |
| `zcfoundroutine (1635-1683)` | `main.c:511-524`：数学逐字（1/4 滤波、advance、busy-wait、`SET_AND_ENABLE_COM_INT(waitTime)` 对标上游 `ARR=waitTime`） | 完全一致（算法）+ 片级适配（寄存器） | — |
| 主循环失步/超时 bookkeeping（`2072-2088` desync、`2049-2070` bemf_timeout、`e_com_time` 平均） | production 主循环只有 `escSerialPoll()` + pending 蜂鸣消费；无 desync/bemf_timeout/e_com_time | 明确行为变化（功能缺失） | 见 §13 R1（stuck-rotor 保护默认开启但无实现）。不修，记录。 |

## 6. PWM / COM 事件

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| `g431/phaseouts.c:296-338`：`comStep` 1 基（1:A-B … 6:A-C），A 高边斩波 + 对侧低边开 + 第三相悬空；`allOff`=三相悬空；`fullBrake`=三相低边短接 | `phaseouts.c:52-127`：step↔相位对映射与上游一致；字码逐字取自 Icey 参考（`0x81/0x01/0x08/0x18/0x10…`）；每次改 CCER 后 `EGR=0x20`（COMG，`CR2.CCPC=1` 下必需）；`allOff()` 另加关 ENABLE（安全统一入口） | 片级适配 | STM32 GPIO 模式机→PWMA CCER 字，语义经参考板验证。`CR2=0x21` 的 b5 是 MMS（TRGO 给 ADC），不是 COMS，无额外 COM 源。`generatePwmTimerEvent()=0x01`(UG) 与换相 `0x20` 不混用。 |
| `fullBrake` 低边短接制动 | `phaseouts.c:150-156`：`0x88/0x08` 在 `BKR=0x88/OISR=0x00` 下实际=三相悬空（滑行），**不是制动**（文件内已警告） | 明确行为变化（硬件语义存疑） | 默认 `brake_on_stop=0` 路径不经过；`brake_on_zero_throttle=1/2` 的 temp_comp_pwm 切换不受影响。§13 R4，上板必测，不修（改字码无示波器验证风险更高）。 |
| `allpwm/twoChannelForward/twoChannelReverse/proportionalBrake` | 存在但 production 控制链不用（`proportionalBrake` 输出路径、brushed 上游 `runBrushedLoop` 无调用） | 片级适配（保留 HAL 全集） | 未调用是预期的（L16 属正常残留）；`fullBrake` 仅 `brake_on_stop` 分支用。 |

## 7. duty / ramp / PID / limits / brake

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| `doPidCalculations (579-603)` | `main.c:229-241`：逐字，`int32_t` 显式宽度（C251 `int`=16 位） | 完全一致 + 片级适配（宽度） | `fastPID` 本移植已是 32 位字段（`common.h:6`），无需再改。 |
| 电流环钳位 `[minimum_duty_cycle, 2000]`（`1446-1451`），目标 `limits.current*2*100` | `main.c:618-623`：钳位 `[1, 2000]`，目标 `limits.current*200L`（同值） | 明确行为变化（下钳位） | 限流本可压到 1 而不是 minimum_duty；默认 `limits.current=10` 环路活跃。属保护强度差异，§13 R5 记录；不修（改钳位需台架确认最小占空比行为）。 |
| `duty=(duty*tim1_arr)/2000)+1`（armed&running，`1517`） | `main.c:666`：无 `+1` | 明确行为变化（±1 LSB） | 1/2000 占空比差，可忽略；允许。 |
| 启动 `last_duty_cycle=min_startup_duty`（`1212`） | 无（`motorStartTick` 不置） | 明确行为变化（小） | ramp 首拍从旧值起算而非最小启动占空比；§13 R5 记录。 |
| ramp 选择（`1487-1495`，`average_interval>500` 高低速分界） | `main.c:630-637`：同结构，用 `commutation_interval` 代 `average_interval` | 片级适配 | 无平均数组的直接替换，单调性同；允许。 |
| `brake_on_zero_throttle>2` 倒计时（`1529-1538`，主循环 1s 滴答递减） | `main.c:640-643`：每 20kHz tick 递减 | 明确行为变化（计时单位） | 默认值 0 路径不经过；若配 3..9，含义从“秒”变成“50µs 拍”。§13 R5 记录；不修（默认关闭，改了也测不了）。 |
| `getSmoothedCurrent (820-831)`：50 点滑动平均；`battery_voltage` 7/8 IIR（`2168/2173`）；1kHz `PROCESS_ADC_FLAG` 节奏 | `main.c:243-254`：4 点滑动平均直读 `ADC_raw_current`；`battery_voltage` 每 tick 由单样本直算（`548-551`），无 IIR | 明确行为变化（滤波深度） | 电流环噪声/响应不同；低压判据吃单样本噪声（叠加 §8 低压立即关断，§13 R2）。采样率结构不同（上游主循环 1kHz 标志 vs 本移植 20kHz 直读），非简单调参可对齐；不修，记录。 |
| 速度环（`use_speed_control_loop/drive_by_rpm`）、`variable_pwm`、`USE_STARTUP_BOOST` | 无（默认 `variable_pwm=0`，tim1_arr 固定 `PWM_AUTORELOAD`） | 明确行为变化（编译期关闭路径） | 设计书 §5.2 关闭清单内；默认值下上游亦不经过。允许。 |
| 低压保护：主循环双模式（`==1` 按电芯 / `==2` 绝对值）+ `low_voltage_count>10000` 约 10s 持续才关断（`2180-2207`） | `main.c:644-662`：单样本 `<2500mV` fail-closed + 按电芯立即 `stopMotor()+return`（本 tick 不再写 PWM，由门禁钉住顺序）；无 `==2` 绝对模式，无持续计数 | 明确行为变化（保护时序） | 默认 `low_voltage_cut_off=0`（关闭， blob byte36，与上游默认一致）故出厂行为同为“不保护”；**一旦开启**，本移植比上游激进（单样本立即关断 vs 10s 持续）。§13 R2，上板前必须用可调电源验证误触发率。不修（加 IIR+计数是新保护逻辑，无硬件验证风险更高）。 |

## 8. signal timeout / reset

| 上游 | 当前 | 分类 | 结论 |
|---|---|---|---|
| 主循环 `signaltimeout>(HZ>>1)` armed→`allOff()+NVIC_SystemReset()`；未 armed→`>(HZ<<1)` 同样（`1992-2019`）；`tenKhzRoutine` 尾无条件 `signaltimeout++`（`1569`） | `main.c:668-677`：同双阈值（0.5s/2s）→`stopMotor()+signalLockout()+escSoftwareReset()`（= `IAP_CONTR=0x20` SWRST，SWBS=0 保用户程序启动）；递增只在 `signal_seen` 时（`signal.c:39-45`），且 nFAULT 有效时提前 `return` 跳过超时检查 | 片级适配（复位机构）+ 明确行为变化（两处门） | SWRST 替代 NVIC 是 STC 唯一真复位（AGENTS 共识）。`signal_seen` 门：无飞控台架不再空转复位、行为更稳，允许。nFAULT 门：故障期间抑制超时复位，保持控制台可观测；允许。二进制 `boot=`/`rst=` 可观测（service 镜像）。 |

## 9. nFAULT 瞬时保护（本板独有，上游无此概念）

上游无 nFAULT。`tenKhzRoutine` 入口（`537-546`）+ 尾部 PWM 写后（`668`）双读：
运行中读低→`allOff()+running=0+armed=0+signalLockout()`，回高自恢复；
`signalSetInput`（`signal.c:10`）、`startMotor`（`343`）、`motorStartTick`（`378`）、
`setInput` 零油门分支外均设门；`driverEnable/escSetPowerStageEnable` 双项判据
（门禁 `verify-board-init-order.py` 钉住）。**明确行为变化（新增保护），不锁存、
不停机**——设计书 §4.1/§4.3 契约。允许。

## 10. 串口 KISS 替代输入（上游 DShot/servo/CRSF/PWM 捕获的替代）

11 字节广播帧（`0x0F`/slot×6/公共 `throttle=0`/`counter`/`thr^cnt`/CRC8-X.25，
公共字段非零即拒绝，
CRC 覆盖 bytes 0..9）→ `escSerialPoll()`（主循环，非 ISR 解析）→
本节点槽位 `slot[ESC_NODE_ADDRESS-1]`（地址 1..6）→ §1 注入。序号去重/乱序丢弃、
坏帧不推进序号（`esc_serial.c:81-109`）；`stop` 广播锁存 + `resume`
需零输入解锁（`266-297`）；非点名命令完全静默（双节点防叠加）。
**明确行为变化（输入arrowhead传输层替换），控制语义（§1/§2/§8）不变**。
遥测默认关（blob byte31=0）；`telemetry_on_interval` 非 0 的主动发送路径
上游有、本移植 production 禁止（设计书 §2.3）。允许。

## 11. 固定编译参数 / 禁用路径

- `default_settings[192]`：前 48 字节与上游 `DroneCAN.c:341-347` **逐字节相同**
  （已用脚本核对）；48..191 上游是擦除态/配置器 bin，本移植显式零填
  （tune/CAN/reserved）。`loadEEpromSettings()` 只 `memcpy`，无版本迁移、
  无运行期 Flash 擦写（`eeprom.c:23-26`）。**完全一致（48）+ 片级适配（零填+编译期化）**。
- 上游 `main()` 的版本迁移/`saveEEpromSettings`、`checkDeviceInfo`（bootloader）、
  `setInputPullUp/Down`（输入脚）、温度（NTC→关闭分支，限温取关闭值）：
  无硬件，并入 §5.2 关闭清单。**明确行为变化（删除），设计书内**。
- 关闭：DShot 输入实现、DroneCAN、CRSF/PWM/PPM、bootloader、devinfo、
  sine/gimbal（`AM32_SINE_SUPPORT=0`，`advanceincrement` 写安全零比较）、
  brushed、fixed-duty/speed、速度环、标定、BlueJay 曲、遥测发送。
  门禁 `verify-am32-function-matrix.py` 钉住符号存在 + 禁词
  （`processDshot/DroneCAN/CRSF/HAL_DShot`）+ 192 值 + 低压顺序。
- `map/getAbsDif/get_crc8/update_crc8`（`functions.c`）：与上游
  `functions.c:26-39/42-72/109-141` **逐字一致**（含递归 `map` 的中点舍入语义）。

## 12. 当前实测状态（2026-10-12）

- service `@1 ping` 已实测返回 `PONG node=1 fw=2.21`。
- production 上电启动蜂鸣已可听到；连续电机旋转仍未验证成功。
- power-bringup `gate on` 唤醒后 nFAULT 可恢复高；最新 `/dev/ttyACM1` 捕获中静态 step 2、step 3 均能产生 HOC，LOA 保持低，ENABLE 保持高，nFAULT 保持高。
- 最新 200 ms/div 长窗口重复 step 3 约 1 秒，未复现历史上的重复 nFAULT 低脉冲；2026-10-11 的重复低脉冲保留为间歇性历史证据，不作为当前已复现结论。
- 完整 `tools/test-power-bringup.py /dev/ttyACM1 --node 1` 的 200 ms/div 捕获显示：ENABLE 上升约 10 us 后 nFAULT 低约 382 us，nFAULT 恢复约 284 us 后 HOC 动作；该时序符合 DRV8320 唤醒过程。
- `spin test 100` 只能产生振动（500 us/步、5% 占空比，100 ms 内约 33 个电周期），不能作为 AM32 自动起动/闭环正常的证据。2026-10-13 起由 `drag <d> <ss> <nn>`（12 字符定宽；占空比 1..9%、01..50 ms/步、01..60 步，上限 3 s）取代：它把六个功率组合各保持 `ss` ms，同时统计比较器跳变数 `z=`，并始终以 `alloff` 收尾。`bemf <sss> <p>`（10 字符定宽）在功率级关断后单相观察浮空相 BEMF。两者都是**强制**换相，不查 BEMF，因此不能冒充 AM32 起动路径。判据：转子转动且 `z>0` → 功率级/相序/门极路径正常；转子转动但 `z=0` → BEMF 链路（分压→CMP+→虚拟中点→CMPRES）未到达比较器；`drag` 期间 nFAULT 拉低 → 该功率组合故障，回到静态 `step` 表。配套 `tools/test-open-loop-drag.py`（不改硬件时可 `--selftest`/`--dry-run`）。**尚未上板实测。**
- 示波器稳定操作记录：SDS824X HD 使用 `192.168.10.2:5025`、`CHDR OFF`；门极捕获通道为 C1=HOC、C2=LOA、C3=nFAULT、C4=ENABLE；`2 us/div` 用于边沿，`200 ms/div` 用于唤醒/间歇故障；读取停止帧前不再查询状态或发送会覆盖停帧的配置；最新稳定控制口为 `/dev/ttyACM1`。
- 当前核心问题仍是“能蜂鸣但没有验证连续起转”：固定换相/门极输出已部分验证，生产 BEMF 零交叉、自动起动和闭环换相仍未验证成功。

## 13. 未修复的残留风险（按可能性排序，上板前必读）

- R1 失步/堵转保护缺失：默认 `stuck_rotor_protection=1` 但 `bemf_timeout/
  desync_check/e_com_time` 机理未移植（§5）。缓解：电流环默认活跃
  （`limits.current=10`→目标 2000）可限堵转电流；但电机仍会持续给占空比。
  台架必须做堵转试验，确认电流与温升可接受，否则不得带桨。
- R2 低压立即关断 + 单样本电压：开启 `low_voltage_cut_off=1` 后，
  单个噪声 ADC 样本即停机（上游要 10s 持续）。默认 0（关闭）故出厂无影响；
  开启前必须用可调电源做误触发率试验。
- R3 `fullBrake` 实际是滑行（§6）：`brake_on_stop` 非 0 时“刹车”语义不成立。
  默认 0 不经过；要用刹车先上板验证字码。
- R4 电流平滑 4 点 vs 50 点 + 电压无 IIR（§7）：电流环对噪声更敏感；
  台架看限流环是否抖动，必要时再加深窗口（改动需重测 20kHz 占用）。
- R5 小偏离组：PID 下钳位 1 vs minimum_duty（§7）、`last_duty` 启动初值、
  duty 缺 `+1`、brake 倒计时单位（§7）：默认参数下不可达或 ±1LSB；
  改参数启用相关功能时重审。
- R6 20kHz 最坏占用、`delayMicros` 系数、BEMF 中点、COM 时序：
  沿用 AGENTS.md“上板前必读”，本次未变。
- R7 ENABLE 每次开/关触发 nFAULT 短暂下拉（2026-10-11 记录并核对）：
  DRV8320 预期行为（手册 §7.4.1：上下电期间 nFAULT 保持低，不超过 tSLEEP/tWAKE，
  tWAKE 最大 1ms），非硬件故障；网表 `U2.18/U10.18(MODE)=GND` 与之一致。
  核对结论：(a) P3.3 无下降沿外部中断（`EX1/P3INTE/P3IM0/P3IM1` 只在厂商头定义，
  `app` 无写入，向量只用 1/4/5/20/21），误判路径不存在；(b) 原实现曾在
  `driverEnable()` 拉高后立即复读 nFAULT，tWAKE 窗口内可能单次拒绝；现已改为只做拉高前
  预检和 ENABLE 电平确认，稳定性检查由调用方在等待后完成。
   ⚠ 2026-10-13 追加：这个「ENABLE 电平确认」本身一度是坏的 —— 紧接 `SETB P3.5` 的
   `MOV C,P3.5`（两条指令相邻）**读到旧电平 0**，于是 `driverDisable()` 在 300ns 后把
   ENABLE 拉回，`gate on` 恒回 `ERR … gate=0`，功率级永远放行不了（生产路径
   `main.c:522` 同样受害）。示波器单次实测：引脚 10ns 内到 4.94V、保持约 300ns，
   nFAULT 全程为高 —— 见 `docs/bringup/artifacts/README.md`。修复：回读改成
   **限时轮询**（`DRIVER_ENABLE_SETTLE_TRIES=32`，约 3.3µs），读到期望电平即通过，
   只有引脚始终不跟随才判失败（安全性不降）；`gate on` 回包新增 `rd=` 显示回读值。
   (c) `startMotor→motorStartTick`
  的 40 tick（2ms）现在承担正式启动复核，PWM 在 ENABLE 稳定且 nFAULT 回高后才给；
  power-bringup 的 `gate on` 也用 TMR1 等待保守的 5ms 窗口后复核；(d) 下电顺序符合手册 tRST 要求：
  `allOff()` 先清 CCER（`EGR=0x20`）再拉低 ENABLE；(e) `power-bringup.md` 实测
  `gate on` 单独操作 nFAULT 短暂跌落后回高（`nf=0`），与预期一致。仍需上板确认
  唤醒窗口后的 nFAULT 复核不会误判真实故障。
- R8 DRV8320 6x PWM 极性与死区（2026-10-11 记录并核对，最新门极捕获未改变结论）：
  网表 `U2.18/U10.18(MODE)=GND` = 6x PWM 模式（手册 §8.3.1.1.1），INHx/INLx 均为高有效，
  真值 `00→Hi-Z / 01→H / 10→L / 11→Hi-Z（互锁）`。核对结论：(a) 本移植极性正确——
  `CCMR=0x68`（PWM1）+ `OISR=0x00`（空闲低=关断），与“低端反相/Active Low”隐患不沾边。
  ⚠ 2026-10-13 更正：R8 原文还写着「CCER 极性位全 0」，但六个换相步其实**置了**
  `CCnNP`（极性位），并且**从未置** `CCnNE`（低边使能位）—— 见 R9。(b) 互补 `1/1` 由 PWMA 硬件死区保证永不静态 `11`
 （死区内 `00`→Hi-Z 滑行一拍，安全），`DEAD_TIME=35`（48MHz 下约 729ns）量级合理，
  但未用示波器对 FET 开关波形标定；(c) `11→Hi-Z` 互锁是兜底而非正常态，
  换相/斩波重叠交越仍会表现为相线 Hi-Z + 可能的 VDS_OCP。历史 `step 3` 重复
  nFAULT 现象尚未在最新 `/dev/ttyACM1` 长窗口捕获中复现；不据此修改字码，仍待
  生产 BEMF/闭环证据及必要的 `GLA/GHC/GLC`、VM/电荷泵测量后定论。
- R9 六步换相低边返回相从未使能（2026-10-13 发现并修正，**已上板验证**）：
  **现象**：生产镜像启动蜂鸣可闻，但转子不转、只振动；最新静态 `step 2/3` 捕获
  里 HOC 有效而 LOA 保持低、ENABLE/nFAULT 正常。
  **根因**：上游 `comStep` 每一步都是「一相高边斩波 + 对相低边常通 + 第三相悬空」
  （`docs/ref/AM32/Mcu/g431/Src/phaseouts.c`：`case 1: phaseAPWM(); phaseBLOW();
  phaseCFLOAT();`），但移植的六个 `phaseX()` 只置了高边使能位 `CCnE`，把对相写成
  `CCnNP`（**极性**位，不使能输出），从未置低边使能位 `CCnNE`：
  `phaseAB` = `CCER1 0x81`（CC1E + CC2NP）、`phaseCA` = `0x08`（CC1NP）、
  `phaseCB` = `0x80`（CC2NP）、`phaseBC`/`phaseAC` = `0x08`（CC3NP）。
  于是每一步只有一相高边在斩波、另两相两个管子都关，相线没有回流路径，电机不产生
  任何持续转矩 —— 这与 `phaseouts.c` 自己的 CCER 真值表（`0 0 → 该相悬空`、
  `1 0 → 低边常关`）、手册 §27.9.17、厂商 `zf_pwm.c`（低边使能位就是 b2/b6）都矛盾。
  **为什么蜂鸣仍然可闻**：单相斩波仍把边沿电流打进两个悬空相（电机像喇叭），
  所以“能蜂鸣”是**单相驱动**的特征，不是功率级正常的证据。
  **旁证**：`fullBrake()` 写 `0x88/0x08`（只有极性位）被作者注释为「实际效果是三相
  全悬空（滑行），不是下管短接制动」—— 这正是“CCnNP 不使能输出”的直接实测。
  **修正**（BC6H，非互补/互补）：step1 `0x41`/`0x45`+`0x00`、step2 `0x40`+`0x01`/`0x05`、
  step3 `0x04`+`0x01`/`0x05`、step4 `0x14`/`0x54`+`0x00`、step5 `0x10`/`0x50`+`0x04`、
  step6 `0x01`/`0x05`+`0x04`。每步导通的相、相序、方向、监视相与上游逐字一致，
  **不是控制律改动**，只是让该组合真的出现在引脚上。
  **自检**：power-bringup 的 `pwm test 5` / `step N` / `drag` 新增 `lo=`（回读 CCER 里
  已使能的低边返回相个数），合法 ≥1、`lo=0` = 只有高边；修正前 `0`、修正后 `1`。
  这是静态寄存器判据，**不证明相序** —— 相序仍要 `drag`。
  ✅ **2026-10-13 已上板验证**（该镜像 + `@1 gate on` 回读修复一起烧录）：
  `pwm test 5` → `lo=1`、`step 1/2/3` → `lo=1`、`drag 5 20 60` → `z=998 lo=1 nf=0`、
  `drag 9 50 60` → `z=2894 lo=1 nf=0`、`drag 9 20 60` → `z=1226`、`drag 7 50 60` → `z=2734`，
  全部 `nf=0`。**功能判据**：转子按步进方式一格格前进（操作者观察），说明相线有真实
  电流回路、六步相序与方向正确 —— 修正前同样的命令只能让电机振动。
  ⚠ `z` 不是转速计：步进从 50 ms 改到 20 ms（电频率 ×2.5）时 `z` 几乎不变
  （每次约 1000 次/秒），说明它是驱动期间的振铃/噪声，只证明浮空相到达比较器。
  ⚠ C1/HOC 与 C2/LOA 两路探头在 `step 3`、`step 2` 下呈现相同形状且高电平 7.9 V
  （高于 5 V 逻辑脚），**探头标签需重新核对**，不能据此谈死区。
  **刻意未动**：`fullBrake()`（真制动还牵扯主循环每周期覆写 CCR，见其文件内注释）、
  `twoChannelForward/Reverse`（brushed 路径）、`proportionalBrake()`（已同时置
  `CCnNE`+`CCnNP`，本来就制动）—— 都不在正常六步路径上。
- R10 `actual_current` 单位比上游小 100 倍，导致**电流限制完全失效**（2026-10-13 发现并修正）：
  **单位依据**：上游 `Src/kiss_telemetry.c:19` 明文注释 `// current in centiamps`，
  且 `makeTelemPackage(..., actual_current, ...)` —— 所以上游 `actual_current` 是
  **厘安（A×100）**。所有下游消费者都按这个单位标定：电流环目标
  `eepromBuffer.fields.limits.current*2*100`（本工程 `main.c:794` 原样搬来）、
  `consumed_current += (actual_current<<16)/360`（mAh 计）。
  **本移植的错误**：`raw*ADC_MILLIVOLT_REF/(4095*MILLIVOLT_PER_AMP)` 满量程只有
  100（即 A），比上游小 100 倍。于是 `error = actual - target` 恒为大幅负值
  （例：实际 20A 读成 20，目标 102*200=20400）→ `pid_output` 被负向饱和在
  `-output_limit`（本工程 `currentPid.output_limit=100000`）→
  `use_current_limit_adjust -= pid_result/10000` 每毫秒**加 10**，一直顶到上限
  2000（=100% 占空比）→ **电流限制形同不存在**，起动时占空比可以一路爬到 100%。
  **修正**：补 ×100，满量程 10000 厘安 = 100A（12 位 ADC、5000mV 参考、
  INA180A2 50mV/A）。
  **为什么能不同**：上游 16 位 ADC + 3300mV 参考 + 独立 `CURRENT_OFFSET` 零点，
  本板 12 位 + 5000mV 参考 + INA180A2；公式形式可以不同，但**单位必须与上游一致**，
  否则与上游搬来的阈值/目标值不匹配。
  **旁证**：生产镜像开环起动时占空比爬到 60–100% 后 DRV8320 报 nFAULT（见
  `docs/bringup/power-bringup.md` 的生产起动捕获）；修好单位后限制才可能真正压住电流。
  ⚠ 上板验证：`@1 gate on` 在修复后的镜像上回 `gate=1 nf=0 rd=1` ✓（该修复本身已确证）；
  但**默认 `limits.current=102`（=204A）本身就远高于该硬件能承受的电流**，
  单位修好也不等于限制生效，需要一并把参数调到该硬件的合理值（已改为 30 = 60 A）。
- R12 `setInput()` 里的起动触发在 20kHz 循环里被反复重放（2026-10-14 发现并修正）：
  **背景**：上游 `setInput()` 是"每收到一个输入帧"调用一次（200–500Hz），本移植把它放在
  20kHz 循环里。而 `setInput()` 里有 `if(armed && !running) { allOff(); startMotor(); }`，
  于是**每个 50µs tick 都重放一次**：`startMotor()` 把 `motor_start_wait_ticks` 重新写成
  `MOTOR_START_WAKE_TICKS(40)`，等待永远数不完，ENABLE 以 20kHz 被反复拉高/关断。
  **实测**（临时诊断镜像，示波器）：ENABLE 高电平仅 **60µs**（应为 2ms 以上）、
  DRV8320 每次都要走唤醒瞬态并拉低 nFAULT 约 **1.1ms** → 20kHz 环路的 nFAULT 瞬时保护
  把 `armed` 清 0，电机永远起不来；`@1 status` 呈 `a=1 →（推油门）→ a=0`。
  **修正**：`if(armed && !running && !motor_start_pending) { allOff(); startMotor(); }` ——
  `motor_start_pending` 正是"本次起动进行中"的标记（`startMotor()` 置位、
  `motorStartTick()` 在完成或失败时清零），用它门控即保留上游语义又不再重复触发。
  **修正后实测**：ENABLE 单次脉冲、100ms 窗口内保持高；nFAULT 仅一个 **381µs** 低脉冲
  （正是手册 tWAKE 的量级），且失败后能**自动重新解锁**（不再锁死）。
- R13 20kHz 循环实际节拍约 110µs（设计 50µs），ISR 占用过高（2026-10-14 实测）：
  **测法**：解锁门要求 `adjusted_input==0` 持续 `LOOP_FREQUENCY_HZ(20000)` 个 tick；
  实测从"非零油门回到零"到重新 `a=1` 用了 **2.20 s** → 单 tick ≈ **110µs ≈ 9kHz**，
  即周期是设计值的 2.2 倍。对应 AGENTS.md「上板前必读 #1」预估的最坏情况
  （三路 PID 同开时 55%–111%）。**未修复**，列为已知风险；若后续出现零交叉/换相
  时序偏差，优先按该条排查（降低 `LOOP_FREQUENCY_HZ`、或按参数关掉不用的 PID 环）。
- R14 ADC 数据链未交付样本，`@1 status` 的 `v=0`（2026-10-14 发现，**未修复**）：
  `battery_voltage` 由 `ADC_raw_volts` 计算（`main.c:732-736`），实测恒 0；
  说明 ADC 转换结果没有进入 `ADC_raw_volts`/`ADC_raw_current`。
  **后果**：`actual_current` 恒 0 → **软件电流限制永不生效** → 占空比无上限压住 →
  一带载即过流、DRV8320 报 nFAULT、`armed` 被清（这正是当前起转的最后阻塞点）。
  低压保护恰好被 `low_voltage_cut_off=0` 关闭，所以 v=0 本身不阻塞，但**电流限制失效**
  是真阻塞。下一步：核对 PWM 触发 ADC 的事件配置与 ADC 中断（向量 5）是否真的在跑。
- R11 油门广播帧按 11 字节/6 槽解析，与设计书 §6.2 的 9 字节帧不符且下标差 1（2026-10-14 发现并修正）：
  **现象**：生产镜像永远不起转（`@1 ping`/`@1 status` 正常、BEMF 链路正常、功率级正常）；
  控制台 `@1 status` 的 `i=`（= `signalGetInput()`）在发油门 0 与 100 时**恒为 1058**。
  **定位**：1058 = 1000 + 15×1000/255 → 固件把 **`0x0F`（帧头）当成了油门值 15**。
  代码用 `throttle_frame[ESC_NODE_ADDRESS-1U]` 取油门 —— 对 node 1 即 `frame[0]` = 帧头。
  **设计书 §6.2 与 AGENTS.md「串口油门」一致地规定 9 字节帧**：
  `[0]=0x0F`、`[1..4]=erpm[0..3]`（各节点取自己槽位）、**`[5]=throttle`（全体共享）**、
  `[6]=counter`、`[7]=throttle^counter`、`[8]=CRC8 覆盖 [0..7]`。
  而实现是 11 字节 + 六个"每节点油门槽"，并校验 `frame[7]==0`、`frame[9]==frame[7]^frame[8]`、
  CRC 覆盖 10 字节 —— 于是**真实飞控的 9 字节帧完全解析不了**，而配套的
  `tools/test-production-throttle.py` 又按错误的 11 字节格式发帧（两者自洽、一起错）。
  **后果**：`throttle` 恒为 15 → `input_us=1058` → `adjusted_input≈151≠0` →
  **AM32 解锁门（要求 `adjusted_input==0` 持续约 1 秒）永远打不开** → 永不起转。
  **修正**：`ESC_SERIAL_THROTTLE_LEN` 11→9；`finishThrottleFrame()` 按 §6.2 逐字节改写
  （油门取 `frame[5]`、eRPM 取 `frame[ESC_NODE_ADDRESS]`、counter 取 `frame[6]`、
  校验 `frame[7]==frame[5]^frame[6]`、CRC8 覆盖 `[0..7]` 存于 `frame[8]`）；
  主机侧 `tools/test-production-throttle.py` 与 `tools/verify-esc-protocol.py` 同步改为 9 字节。
  ⚠ 这是**协议实现**修正（设计书即契约），不是控制律改动。
  ✅ **2026-10-14 上板验证**（service 镜像 + 9 字节帧，读控制台 `@1 status` 的 `i=`）：
  发油门 0 → `i=1000`、油门 30 → `i=1117`、油门 100 → `i=1392`、回到 0 → `i=1000`，
  与 `1000+throttle*1000/255` 完全一致；修复前这三种油门**恒为 `i=1058`**（帧头 15）。
  **旁证**：p17-bringup 镜像（独立构建）能正常收发 → 时钟/UART/接线全部正常，
  从而把故障范围锁死在协议解析层。
