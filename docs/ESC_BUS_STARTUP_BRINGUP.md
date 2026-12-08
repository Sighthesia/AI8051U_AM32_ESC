# ESC Bus 飞行版起转排查（2026-12-07）

本文只记录**可复用的结论与判据**。单次实验的原始 CSV 在
`firmware/DirectApp/bench/`，镜像归档在 `bench-variants/`。

## 1. 现状

| 层 | 状态 |
|---|---|
| ESC Bus 收发、CRC、超时 | ✅ |
| 在线参数（READ/WRITE/SAVE）与掉电持久化 | ✅ |
| 输入层（解锁/油门/占空比）由 `escbus_app.c` 自己拥有 | ✅ 可编程到任意占空比 |
| 遥测（TEL）回传 | ✅ 但**起转期间必须关闭**，见 §2 |
| AM32 换相引擎从轮询路径转闭环 | ❌ 未达成（`old_routine` 恒 1） |
| 电压/电流标定、`current_limit` | ⬜ 未开始 |

## 2. 硬结论：TEL 会破坏换相时序

同一镜像、同一钉值油门（台架 14.9%），只改变飞控侧的发帧与轮询：

| 飞控侧 | CTRL 帧 | TEL | 电机 |
|---|---|---|---|
| `SERVO_ESCB_PASS=1` | 无 | 无 | 平滑 |
| `SERVO_ESCB_POLL=0` | 1 kHz | 无 | 平滑 |
| `SERVO_ESCB_POLL=1`（默认） | 1 kHz | 每 6 ms 一帧 | **抖动** |

一帧 TEL 是 22 字节 / 484 µs 的 UART1 TX DMA。结论：**起转阶段不允许有 TEL
流量**。已实现 `ESC_BUS_TEL_GATE_COUNTS`（targets.h）：`old_routine` 未清或
`zero_crosses` 不足时不回 TEL；飞控是轮询设计，丢几次回复不影响使用。

复现：
- 能转的基线：`tools/flash/stcgal_flash.py --image ss15hold --run`（台架镜像，上电即自转）
- 局部实验镜像：`build_escbus_rx.py --node3-bench-pin`（台架钉值 + 总线接收路径）

## 3. 已修缺陷（每条都有实测判据）

| # | 缺陷 | 现象 | 判据/位置 |
|---|---|---|---|
| 1 | `setInput()` 在 20 kHz ISR 里按 5 kHz 调用 | 主循环被饿死 → UART 环形缓冲溢出 → 反复解锁、解锁音被打断 | 降到 2 kHz（与 `bench_run` 同）后 `armed` 只置一次 |
| 2 | `loadEEpromSettings()` 覆盖 `eepromBuffer`，`escbusAppInit()` 读到非法节点地址 | 电调会解锁但**永不回 TEL/PARAM**（`escbus_build_tel()` 拒绝 1..6 之外地址） | `ESC_BUS_FORCE_NODE_ADDRESS` 固定地址后立即恢复；EEPROM 里实际存的是正确值 |
| 3 | `ESC_BUS_STARTUP_DUTY_CAP` 的生效代码写在 RX 溢出分支里 | 起动限幅永远是 200（10%），链路正常时从不抬升 | 搬到 `escbusAppInit()` 后 `startup_max_duty_cycle` 到 2000 |
| 4 | 总线直灌输入时三道占空比钳位无人抬，AM32 `map(input)` 不可靠 | setpoint 300 仍只得到 duty 200 | 输入层接管「油门→占空比」换算 |
| 5 | AM32 失步分支把 `last_duty_cycle` 打回 `min_startup_duty`(200) | `setpoint=759` 时 duty 死守 200 | tick 末尾二次落定（`escbusAppMotorPostTick()`）后 duty 跟随到 798 |
| 6 | 零油门时状态机停在 START，占空比仍滑向起转值 | 「零油门带 30% 占空比」 | 油门 < 死区时落回 ARMED 且目标占空比 0 |
| 7 | TEL 干扰换相 | 见 §2 | 遥测门 |
| 8 | `ET0`（TMR0 换相定时器中断）在 release 初始化里被排除 | 与台架镜像的行为差异之一 | 补测**无改善**，已撤回；见 §5 |

## 4. 诊断手段（可复用）

1. **诊断 TEL 载荷**：`ESC_BUS_TEL_DIAG`（targets.h）把内部状态塞进协议字段，
   经 MAVLink `ESC_TELEMETRY` 回读。字段含义随版本变化，读之前先看
   `escbusAppBuildTel()` 里的注释块。
2. **`tools/escbus/bench_drive.py`**：宿主机/经飞控桥直接发 CTRL、解原始 TEL。
   注意经飞控 SERIAL_CONTROL 桥接时帧会大量 CRC 错，**不适合实时控速**，
   只适合读。
3. **`SERVO_ESCB_PASS=1`**：飞控停发所有帧，是判断「干扰是否来自收发」的零成本开关。

## 5. 死胡同（不要再试）

- 只调参数（`startup_power`、`motor_kv`、`startup_duty_percent`、`stuck_rotor`、
  `comp_pwm`）无法让电机起转；
- 关 ADC DMA（`DIRECT_APP_ADC_ENABLE=0`）无改善；
- 把状态机钩子放到 `tenKhzRoutine` 开头（与 `bench_run` 同位置）无改善；
- 在 release 初始化里补 `ET0=1` 无改善（且它是 `d1b2836` 特意去掉的隐患，已撤回）。

## 5.1 飞控侧（2026-12-08 追加）

给飞控驱动加了两处**只读调试手段**（不改控制逻辑）：

| 改动 | 作用 |
|---|---|
| `escbase_last_tx[8]`（`thread()` 在组帧后拷贝） | 用 SWD 直接读"这一帧到底发了什么"，把「飞控算对了」与「线上发出去了」分开 |
| `SERVO_ESCB_FORCE`（参数 11） | 台架专用：置 1 且未 armed 时每环刷新窗口，绕开一次性握手（实测单次 `SERVO_ESCB_TEST` 写入经常被丢，只有连写上百合才生效） |

SWD 实测（8 MHz，`-t cyt4bb7cee`）：

```
escbase_bench_node     = 3          <- 参数到位
escbase_bench_throttle = 64         <- 25 % 换算正确
escbase_bench_until_us = 非零       <- 窗口真的开着
escbase_last_tx        = 00 00 40 00 00 00 01 06
                                  │        └ ARM=1
                                  └ thr[2]=0x40=64 -> 节点 3 收到 25 %
```

**结论：飞控 → 电调的控制帧是正确的。** 剩余问题全部在电调侧（收到
`ARM=1` + 25 % 后电机仍然完全静止）。

### 烧写飞控的注意事项

- 用 `pyocd load build/UluluDriveDayun/bin/arducopter.hex -u 134244834153 -t cyt4bb7cee -f 8m`；
- **烧完必须给飞控断电再上电**，否则表现为"启动即崩"（PC/SP 都落到
  `0x28000ffc`、无 MAVLink）。这条已两次复现，不是固件问题；
- 构建用 repo 的 venv：`.venv/bin/python ./waf copter`（系统 python 缺 `empy`）；
- 链接后可用 `nm build/UluluDriveDayun/bin/arducopter | grep escbase_` 取调试全局地址。

## 5.2 电调侧当前状态

- `release_sm_r24`：起转期间每秒放行 **1 帧** TEL（`ESC_BUS_TEL_GATE_SLOW_TICKS`），
  原来完全静默导致什么都看不到；
- 实测拿到 `ARM=1 / throttle=64` 后：状态机进入 START、`duty` 到 300（15 %）、
  `running=1 / old_routine=1`，但 `rpm` 始终 0 —— 桥臂有占空比、电机完全静止。

## 5.3 电调侧最后一次实测（r25，遥测门全开）

拿到 `ARM=1 / throttle=64` 之后的行为：

```
duty      = 300  恒定（15 %，不再被压回 0）
target    = 549   （输入层换算正确）
lastSeq   滚动     （帧持续在进）
flags     0x4B/0x4F 交替   （desync 位反复置位）
rpm       = 28   恒定（电机完全不转）
```

对照：同一块节点 3 烧 `ss15hold`（台架钉值、占空比 **298**）可以平滑起转。
所以剩余差异已经缩小到「输入层钉值与 `bench_run` 的差异」这一点，
不再是链路、窗口、ARM、油门或占空比的问题。

### 与 bench_run 的已知差异清单（下次逐项二分）

1. `bench_run` 在 arm 时写 `eepromBuffer.eeppack.stuck_rotor_protection = 0`、
   `stall_protection = 0`、`brake_on_stop = 0`、`bi_direction = 0`；
   本工程只在线改了 `stuck_rotor`，其余靠 EEPROM 默认值。
2. `bench_run` 还置 `zero_input_count = 0`、`armed_timeout_count = 0`（本模块未清）。
3. `bench_run` 的占空比是 298，本模块起转段是 300。
4. `bench_run` 从不调用 `escbusAppStop()`；本模块在状态切换时会调。

## 5.4 过零链路实测（r27/r28）

诊断载荷轮转上报 `zero_crosses / bemfcounter / min_bemf_counts_up / filter_level`，
在“ARM=1、25 % 油门、duty=300、old_routine=1”的失败态下读到：

| 量 | 实测 |
|---|---|
| `zero_crosses` | 0–3，几乎不涨 |
| `bemfcounter` | **0–4** |
| `min_bemf_counts_up` | 2–4（`TARGET_MIN_BEMF_COUNTS` 的正常取值） |
| `filter_level` | **12（最高档）** |
| `commutation_interval` | 6 500–16 000（0.5 µs 单位 → 3–8 ms 的开环踢） |

**结论：阈值不是瓶颈，`bemfcounter` 才是** —— 20 kHz 采样下连续同极性
最多只有 4 次，过零自然几乎判不出来。`filter_level` 停在 12 说明 AM32 认为
`zero_crosses < 100 && commutation_interval > 500`，也就是它自己也知道“还没
进入正常换相”。

注意：早期一次读数把 75/76 当成 `min_bemf_counts_up`，那是 100 Hz 采样下的
混帧误读，**不要**据此去调阈值。

## 5.5 输入层与 bench_run 的最后两处差异（r29）

r29 把「占空比与斜坡」还给 AM32（只钉输入变量 + 硬上限 298，与 `bench_run`
同路径）后，`duty_cycle` 掉到 **2–4** 并不再上升。这说明斜坡基准每 tick 被
压回原点，同时暴露出两处尚未对齐的差异：

1. **START 阶段发布的值**：`bench_run` 直接发布目标油门（`newinput=319`
   → `map()` 后 duty 298）；本模块在 START 仍发布 `motorSmStartThrottle()`
   （`newinput=223` → duty 203），并且总线 25 % 只映射到 `newinput=243`
   → duty 223，正好落在「必抖」的 11 % 边缘。**测试时 `--throttle 14`
   才等价于 `ss15hold` 的 298**。
2. **斜坡基准**：`bench_run` 不写 `last_duty_cycle`，让 AM32 从
   `min_startup_duty` 自己爬；本模块此前一直自己写，掩盖了「斜坡被压回
   原点」这件事。

## 5.6 起转成功的两个真正根因（r33–r35）

前五节记录的所有"占空比给了也不转"的结论，都建立在**输出级根本没开**的
前提上。真正让电机转起来的是这两处，缺一不可：

### 根因 A：镜像从来不是真 release，桥臂从未使能

`build_variants.BASE` 里带 `DIRECT_APP_BENCH_RUN=1`，于是
`directAppHookReleasePwm()` 走台架分支 `directAppBenchReleasePwm()`，而它要求
`bench_ready=1` —— 总线镜像里 `directAppBenchArm()` 是提前 return 的，
`bench_ready` 永远 0。结果：

```
PWMA->CR1 = 0    (计数器未启动)
PWMA->BKR = 0    (MOE 未置位 -> 六路栅极无输出)
```

所有换相、占空比、过零计算都在"桥臂关着"的前提下进行，电机当然一动不动。
修复：`build_escbus_rx.py` 里 `release_family = release or release_diag or
release_sm`，三者都用 `RELEASE_BASE`（不含 `DIRECT_APP_BENCH_RUN`）。

**判据**：诊断遥测里 `CR1=129 (0x81)`、`BKR=136 (0x88)`。

### 根因 B：tick 末尾的二次落定把 duty 写回 0

`escbusAppMotorPostTick()` 在 1 kHz 块之后重新落定 `duty_cycle` /
`last_duty_cycle`，但它用的是 `motorSmDuty`；r29 删掉 `motorSmDuty` 的计算后
该值恒为 0，于是**每 tick 都被写回 0**，斜坡永远爬不起来（实测 duty 卡在 2–4）。

修复：恢复 `motorSmDuty` 的斜坡计算（起转段 `ESC_BUS_START_DUTY`、闭环后按
油门线性映射），hook 写的一定是正确值。

**判据**：`duty` 稳定在 298，电机起转（本项目 2026-12-08 首次观察到持续旋转）。

## 5.7 首次在电池下旋转（r36，真实单位遥测）

`--throttle 14`（duty 298）、无桨、6S 电池（24.9 V）：

```
电流   0.34 – 4.58 A
转速   600 – 5714 rpm   （波动很大，换相未锁稳）
电压   24.87 – 24.88 V  （压降很小）
```

**起转打通**，但转速抖动大，说明过零判定仍勉强。下一步是把换相稳住，
而不是继续改起转链路。

## 5.8 安全事故：栅驱被烧（2026-12-08）

在 r37（真 release + 桥臂已使能 + duty 298）上，电机能起转但**持续抖动**，
反复上电数轮后 **DRV8320H 栅驱烧毁**。

条件组合全部指向同一类风险：

- 抖动 = 换相时刻错 → 相电流在错误角度突增（实测峰值 4.6 A 且反复）；
- 软件限流 `current_limit=0`（未标定，等于关闭）；
- 堵转 / 失速保护在 release 默认里虽为 1，但触发后只是停止输出，挡不住
  “错误时序下的持续大电流”；
- 电池供电，没有限流电源兜底。

**规则（写进流程，不是建议）**：

1. 限流未标定、`current_limit` 未开之前，**不得**在“抖动/失步”状态下反复上电；
2. 每次台架旋转都必须有外部限流（限流电源）或保险丝；
3. 出现抖动先停，先取得测量证据（相电压 / 比较器 / 超前角），再改代码；
4. 栅驱损坏后不要只换 DRV8320H 就继续试——MOSFET 可能已击穿，需一起验。

## 5.9 独立分析（Opus 5.5）给出的三条根因与修复

独立只读分析（未修改仓库）复核了 §5.8 的抖动，结论按可信度排序：

### H1（高）遥测门在闭环后全速放开，形成「闭环 → TEL → 失步 → 门关」循环

`escbusAppTelAllowed()` 的放行条件是 `!old_routine && zero_crosses >= 200`，
而本机切入中断模式的门限是 `commutation_interval < 500 us`（约 2860 rpm，
14 极）。实测 600–5714 rpm 的跳动正好跨在这条门限两侧：一旦进闭环，
约 60 ms 后 TEL 恢复每 6 ms 一帧 → 换相被打乱 → 失步 → `old_routine=1`、
`zero_crosses=0` → 门重新关闭 → 再加速。

**修复**：`ESC_BUS_TEL_GATE_COUNTS=65535`（`zero_crosses` 是 uint16 且在
`main.c` 里封顶 10000，运行中永不放开），保留 `SLOW_TICKS` 每约 12 s 一帧
供观测。

### H2（中高）输入层钉住 `last_duty_cycle`，废掉了 AM32 的失步降档与重启爬坡

AM32 失步时把占空比降到 `min_startup_duty/2`，重启再从 `min_startup_duty`
爬坡；本模块每 tick 把 `last_duty_cycle` 钉成 `motorSmDuty`，两步都被抹掉，
失步窗口内 15% 占空比一直压在旧相上。`bench_run` 从不写这两个变量。

**修复**：删掉 `publish` 里对 `duty_cycle_setpoint`/`last_duty_cycle` 的写入
（只保留上限钳位）、删掉 START 入口的写入、删掉前台 `escbusAppMotorPostTick()`。

### H3（中高）失步重启无条件 `startMotor()`

`input.c` 的 `ESC_BUS_EXTERNAL_RX` 分支无条件调用 `startMotor()`，而上游只在
`!old_routine` 时调用。它会盲换相一次并把 `commutation_interval` 重置为
10000，随后轮询模式的 `waitTime` 偏长、换相拖后、反向制动。

**修复**：与上游对齐，只在 `!old_routine` 时调用。

### 分析同时否决的做法

- TEL 心跳/分段发送**无效**（线上活动相同）；
- 提高起转占空比、调 `filter_level`/bemf 阈值**不能**压抖动，只会放大失步电流；
- 再加"tick 末尾二次落定"只会多一个与 AM32 抢写的写者。

## 6. 下一步

1. **先确认飞控的 bench 窗口真的开了**：订阅 STATUSTEXT 看是否打印
   `ESC Bus: bench window 60s`；同时确认载荷里 `thr[BNOD-1]` 是否真的等于
   `BTHR`。最近一轮实测：`armed_cmd=1` 而 **throttle 字节=0**，说明问题在
   飞控侧载荷，不在电调状态机。
2. 窗口确认后再回到换相：目标是让 `old_routine` 由 1 转 0（判据：
   `zero_crosses` 增长、erpm 单调上升、TEL 门自动放开）。
3. 闭环跑通后：采 `throttle,V,I,rpm` → `sim/propulsion_model.py:calibrate_from_bench_csv()`
   → 在线标定 `voltage_divider / mv_per_amp / current_offset` → 开 `current_limit`。
