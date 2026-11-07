# BenchRun 构建（上电蜂鸣 + 自动解锁 + 开环启动 + 闭环 + 永不停机）

> **这不是飞行固件。** 它默认不存在于任何镜像里，只有显式选择 `BenchRun`
> target 才会编进去。用途是**台架**：无桨、限流电源、电机可自由旋转。

被测对象：一块 ESC（U1 + U2 + 对应功率级）。另一路保持默认安全镜像。

---

## 1. 和默认构建的关系

| | `DirectApp`（默认） | `BenchRun`（本文件） |
|---|---|---|
| 编译产物 | `Objects/AI8051U_DirectApp.hex` | `Objects/BenchRun/AI8051U_BenchRun.hex` |
| 电机闸门 | 全关，`directAppSafeIdleLoop()` 永不返回 | 全部宏置 1，走正常 AM32 路径 |
| PWM 输出 | `ENO=0`、`MOE=0`、计数器停 | 使能驱动器后释放给 PWMA |
| 上电蜂鸣 | 不会（走不到） | **会**，`playStartupTune()` |
| 解锁音 | 不会 | **会**，`playInputTune()`（`DIRECT_APP_BENCH_ARM_TONE`） |
| 油门 | 无输入通路（B3） | `bench_run.c` 内部发布固定值 |
| 复位后行为 | 心跳灯，桥臂静止 | 蜂鸣 → 解锁 → 开环启动 |

`Inc/direct_app.h` 里的宏默认值**一个字都没改**（B1 已关，B2–B5 打开，`ACK=0`）。
所有开关只在 `.uvproj` 的 `BenchRun` target 的 `Define` 里：

```
DIRECT_APP_BENCH_RUN=1,
DIRECT_APP_MOTOR_ENABLE_ACK=1,
DIRECT_APP_B2_CLOCK_CLOSED=1,
DIRECT_APP_B3_INPUT_CLOSED=1,
DIRECT_APP_B4_CURRENT_CLOSED=1,
DIRECT_APP_B5_CN3_CLOSED=1
```

`bench_run.c` 用 `#error` 强制要求这些宏同时在位，少一个就编不过——避免出现
“只剩一半开关”的中间镜像。

> ⚠️ `DIRECT_APP_B2/B4/B5_CLOSED=1` 在本构建里**是“允许它在台架上带风险运行”的
> 声明，不是“这些问题已解决”**。B2（时钟未实测）、B4（电流未采样未标定）、
> B5（CN3 协议未实现）在台架之外仍然是打开状态，README §6 的结论不变。

---

## 2. 上电时序

```
复位
 ├─ initAfterReset()                 时钟/IAP 时序
 ├─ directAppInit()                  6 个栅极推挽低、ENABLE=0、nFAULT 输入
 ├─ initCorePeripherals()            时钟、GPIO、CMP(关)、PWMA(ENO=0/MOE=0)、TMR0..TMR11
 ├─ loadEEpromSettings()
 ├─ directAppBenchEnsureSettings()   ★ 空白 EEPROM 时写一份台架默认参数（只此一次）
 ├─ loadEEpromSettings()             ★ 重新读，使 input_type=AUTO_IN 生效
 ├─ [版本/空白检查]                  input_type 合法 ⇒ 不再被强制 disarm
 ├─ 清 armed/inputSet/...            ★ 之后由 bench 重新置位
 ├─ B3 闸门                          B3=1 ⇒ 不进入安全待机
 ├─ directAppMotorEnablePermitted()  全部 CLOSED 且 ACK=1 且 nFAULT 高 ⇒ 放行
 ├─ directAppEnableComparatorZeroCross()  CMPEN=1，CMPOE=0，PCMP=2
 ├─ ET0=1; IE2|=0x40                 换相中断 + 20 kHz 主环开始跑
 ├─ directAppEnableDriver()          ENABLE(P3.5)=1，等 2 ms，复查 nFAULT
 ├─ directAppBenchReleasePwm()       ★ ENO=0x3F、BKR=0x88、CR1=0x81
 ├─ playStartupTune()                ★ AM32 三声上电蜂鸣（此刻驱动已醒，能出声）
 ├─ directAppBenchInit()             ★ 解锁三连音 → 发布油门、置 armed
 └─ while(1) 主循环
      └─ 20 kHz 中断 → tenKhzRoutine → directAppBenchTick
            └─ 每 10 拍（2 kHz）调一次 setInput()
                  └─ running==0 ⇒ allOff() → startMotor() ⇒ 开环第一步换相
```

**三个“必须”的顺序原因**（顺序错了会静默失败）：

1. **蜂鸣必须在 `directAppEnableDriver()` 之后**。DRV8320H 在 shutdown 状态下栅极
   驱动关闭，此时驱动绕组不会响。
2. **`armed` 必须在 `playStartupTune()` 之后置位**。音调函数会反复改写 PWM 预分频、
   自动重装和比较值；如果此时 20 kHz 主环已经在启动电机，两者会互相破坏。
3. **解锁三连音必须在发布油门之前**（`directAppBenchInit()` 开头）。AM32 在
   `armed = 1` 的那一刻调 `playInputTune()`；台架没有油门握手，所以由
   `DIRECT_APP_BENCH_ARM_TONE`（默认 1）在 init 里补放。它同样会改写 PWM 寄存器
   ~300 ms，发布油门后再响就会边响边起转。

---

## 3. 开环 → 闭环是怎么发生的

不是本模块实现的，直接用 AM32 原有状态机：

- `startMotor()`（`commutate.c:318`）先 `commutate()` 走一步，`running=1`，
  `commutation_interval=10000`、`SET_INTERVAL_TIMER_COUNT(5000)`，并挂上比较器中断；
- 随后 `commutation_interval` 从 10 ms 逐步收敛；
- 只要 `commutation_interval` 还没降到 2000 µs，`old_routine` 保持 1，
  过零由 20 kHz 循环里的 `getBemfState()`/`zcfoundroutine()` **轮询**得到
  （即“开环 + 轮询过零”）；
- `zcfoundroutine()` 里 `if (commutation_interval < 2000) { old_routine = 0;
  enableCompInterrupts(); }` ⇒ 之后走比较器中断（向量 21），即闭环。

所以“允许进入闭环”= 不给它设置阻断条件，让它自己跨过那个 2000 µs 的门槛。
**跨不过去就一直停在开环**，这也符合“不停止、持续重试”。

---

## 4. 油门与占空比上限（10 %）

两道上限同时存在，取更严的一边：

| 限 | 值 | 位置 |
|---|---|---|
| 油门行程 | `input ≤ 247`（47..2047 的 10 %） | `DIRECT_APP_BENCH_THROTTLE` |
| 指令占空比 | `duty_cycle_setpoint ≤ 200`（0..2000 的 10 %） | `BENCH_DUTY_CEILING` |

第二道是必要的：`startup_power=60` 时，`map(input, 47, 2047, minimum_duty_cycle, 2000)`
在 `input=247` 处落在 **227**（≈11.4 %），超过 10 %。所以额外钳到 200。

`PWM_MAX_ARR = 1665`（24 kHz @ 40 MHz）时，`duty 200 / 2000` ⇒ CCR ≈ 166 ⇒ **10.0 %**。

---

## 5. EEPROM 只写一次

你的板子 EEPROM 是空白（全 `0xFF`）。空白时 `loadEEpromSettings()` 把
`input_type` 置 255 ⇒ 直接 disarm ⇒ 蜂鸣和解锁都走不到。

`directAppBenchEnsureSettings()` 的处理：

- **只有当整段 512 B 全是 `0xFF` 才写**；一旦有任何非 `0xFF` 字节就当作用户配置，不碰；
- 写入走 `saveEEpromSettings()`，它本身会校验地址与长度都在 `0xFFF800` 保留区内；
- 写完立刻回读校验；回读仍为空 ⇒ `bench_ready=0` ⇒ 后续全部跳过，镜像退回安全待机。

写入的台架参数：

| 字段 | 值 | 说明 |
|---|---|---|
| `input_type` | `AUTO_IN`(0) | 让 `ushot=servoPwm=0` |
| `bi_direction` | 0 | `setInput()` 直接 `adjusted_input = newinput` |
| `motor_poles` | 14 | 7 对极；**按你的电机改** |
| `motor_kv` | **42**（换算 1700，对应 1750KV 电机）| 见下方 §7.6，`0` 会关掉低速限幅 |
| `pwm_frequency` | 24 | 24 kHz |
| `startup_power` | 60 | `min_startup_duty = 120` |
| `advance_level` | 2 | 15° 档 |
| `beep_volume` | 5 | |
| `tune[]` | 全 `0xFF` | ⇒ 用内置三声蜂鸣 |
| `stuck_rotor_protection` | 0 | **按你的要求不自动停** |
| `stall_protection` | 0 | 同上 |
| `brake_on_stop` | 0 | 不停机所以无关 |
| `limits.current` | 0 | ⇒ `use_current_limit=0`，不开电流环 |
| `low_voltage_cut_off` | 0 | 台架不启用 |

> 若之后要改电机极对数，必须**先擦除 `0xFFF800` 段**（或在 STC-ISP 里改 EEPROM 选项
> 重新烧），否则固件会认为“已有配置”而不重写。

---

## 6. 明确不具备的保护

| 保护 | 状态 |
|---|---|
| 过流 | **没有**。ADC DMA 被禁用（buffer 在 `0x010000`，超出 16 位 DMA 地址），`actual_current` 恒 0，`use_current_limit` 也为 0 |
| 堵转 | **没有**。`stuck_rotor_protection=0`，且你要求“不停止” |
| 低压 | **没有**。`low_voltage_cut_off=0`，且电压本身采样不到 |
| 温度 | **没有**。温度通道同样不采样 |
| 信号超时复位 | **被屏蔽**。`benchTick` 每拍把 `signaltimeout` 清零，否则 `main()` 会在 0.5 s 后复位 |
| 看门狗 | 有，但主循环持续喂 |

**唯一的实际保护是限流电源（你的是 5 A）。** 所以：

- 堵转时电流会顶在 5 A 限流点，MOS 和电机持续发热，可能几十秒内烫手；
- 手边要能随时断电（拔 XT30 或关电源），不要靠软件停。

---

## 7. 上机步骤

1. **无桨**、电机可自由旋转、母线经限流电源（先设 **5 V / 0.5 A** 试蜂鸣，再升到
   你的目标电压 / 5 A）；
2. 烧 `bench-variants/base/AI8051U_BenchRun_base.hex`：
   `python3 tools/flash/stcgal_flash.py --image base --run`（详见 `docs/FLASHING.md`）。
   命令里**必带 `--skip-options`**（脚本已内置）：写选项字节会让芯片不再启动。
   **不要用 STC-ISP 手动改 EEPROM 区**，同一个原因，详见 `docs/FLASHING.md` §5；
3. 上电后应该听到**三声上电蜂鸣**（`playStartupTune()`，每声 200 ms）；
   听不到就先换 `--image base_diag` 看 P3.1 的 `stage=eeprom_read`（§7.15），
   卡在那里就是 IAP 被拒，不是固件卡死；
4. 紧接着是**三声短促解锁音**（`playInputTune()`，每声 100 ms，音调与上电音不同），
   对应 AM32 解锁时的确认音。没有这声就是 `DIRECT_APP_BENCH_ARM_TONE=0`；
5. 解锁音结束后电机开始转（开环），P4.1 状态灯 1 Hz 闪；
6. 观察电流表：空载应在几百 mA 量级。**明显偏高或抖动说明换相/极对数不对**，
   立即断电；
7. 要停只能断电（或重新烧回 `--image directapp`）。

---

## 7.5 低速抖动 / 捏停后重启（2026-10-20 修复，待上机确认）

台架观察：只在**低速**时抖动；顺畅转动后用手捏住减速，会重新进入抖动，持续一段时间后再突然变顺畅。
根因是三处独立缺陷，均已修（`ac39ec3`）：

| # | 缺陷 | 后果 |
|---|---|---|
| 1 | `old_routine` 的过零**轮询**整段被 `#ifdef CUSTOM_RAMP` 包住，而该宏从未定义 | `old_routine==1` 时（起转初态 + 失步回退态）**没有任何过零检测**，只能等 45 ms 换相定时器超时 |
| 2 | `zero_crosses < 5` 时把 `min_bemf_counts` 翻倍 | 起转/恢复期的头几次过零比之后慢 100 µs |
| 3 | 失步分支里 `commutation_interval > 1000` 直接 `running = 0` | 手捏减速立刻触发，丢掉转速估算，从 `min_startup_duty/2` 重新开环 |

另外把低速的 `filter_level` 从 12 降到 6（`zero_crosses < 100` 时降到 3）。
注意 `filter_level` **只影响比较器中断路径**（`interruptRoutine()`），轮询路径用的是
`bemfcounter`，两者是独立的轴。

第 3 项的判据改成：瞬时间隔与平滑间隔**同时** > 1000 µs 才 `running = 0`，
这样真正不跟随的转子仍会被停掉，手捏减速的则允许现场重新同步。
45 ms 换相超时与 BEMF 超时计数仍是兜底。

**以上全部只是代码与编译层面的修改，未经上机验证。**

## 7.6 电机参数与低速限幅（2026-10-20 修正）

台架电机：**12N14P，1750KV**。极对数 7，对应 `motor_poles = 14`（正确）。
`BENCH_MOTOR_KV=42` 换算为 `42*40+20 = 1700`，与 1750KV 差 3%，对 `low_rpm_level` 无影响、`high_rpm_level` 差 2，无需调整。

`motor_kv` 原来是 **0，这是错的**。代码里：

```c
motor_kv = (eeppack.motor_kv * 40) + 20;      // 0 -> 20
if (motor_kv < 300) { low_rpm_throttle_limit = 0; }   // 低速限幅被关掉
low_rpm_level  = motor_kv / 100 / (32 / poles);
high_rpm_level = motor_kv / 12  / (32 / poles);
```

| 参数 | 原值(0) | 现值(42，换算 1700，对应 1750KV 电机) | 影响 |
|---|---|---|---|
| `motor_kv` | 20 | **1700** | — |
| `low_rpm_throttle_limit` | **0 关闭** | **1 启用** | 低速占空比上限 |
| `low_rpm_level` | 0 | 8 | 限幅起始转速 |
| `high_rpm_level` | 0 | 70 | 限幅结束转速 |
| `reverse_speed_threshold` | 1000 | 740 | 仅换向用 |

`low_rpm_throttle_limit` 启用后，`duty_cycle_maximum` 在低速只有约
`throttle_max_at_low_rpm = 400`（即 2000 刻度的 20%），随转速升到 2000。
关闭它意味着**低速也按 100% 上限驱动**，这正是低速大转矩脉动、抖动的来源。

注：本构建的油门本身已被钳在 10%（`input<=247`、`duty<=200`），
所以启用限幅后实际仍取更严的一侧，不会超过 10%。

### 设置版本号（避免手动擦 EEPROM）

原来"只在整段空白时才写"的规则，遇到已写入过的板子就会**跳过**，改参数不生效。
现增加 `BENCH_SETTINGS_REV`（当前 **2**），存放在 `eeppack.reserved_1`（偏移 2，
其余固件不使用）：

- 空白扇区 → 写入；
- 已有本构建的块但 revision 旧 → **重写**；
- `firmware_name` 不是 `"BENCH"` → 视为用户配置，**不碰**；
- 写完回读校验 revision，不符则 `bench_ready=0` 退回安全待机。

以后改任何 `BENCH_*` 参数，只需把 `BENCH_SETTINGS_REV` 加 1，重新烧写即可生效。

## 7.7 示波器实测：抖动态 vs 流畅态（2026-10-20）

探头：C1 = A 相（相对 GND）、C4 = A 相上桥 PWM、C2 = ENABLE、C3 = nFAULT。
样本：500 MSa/s（2 ns/点），单次触发。

| 量 | 抖动帧 | 流畅帧 |
|---|---|---|
| ENABLE (C2) | 稳定 4.9 V | 稳定 4.9 V |
| nFAULT (C3) | 稳定 4.9 V，无拉低 | 稳定 4.9 V，无拉低 |
| 上桥 PWM 占空比 | **10.04 %** | **10.03 %** |
| PWM 周期 | 41.61 µs | 41.62 µs |
| A 相上桥扇区内连续 PWM 数 | 6 个 | 4–5 个 |
| 扇区起点间隔 = **电周期** | **730 µs** | **541 µs** |
| 折算机械转速（7 对极） | **≈11 700 rpm** | **≈15 800 rpm** |
| 浮空窗内 BEMF 峰 | 6.9 V | **8.8 V** |
| 浮空窗内凹陷 | 每 41.6 µs 一个、深 **−5.6 V** | 前 46 µs 干净，之后才有 |

> **勘误（2026-10-20 晚）**：本表早先写的 770 µs / 624 µs → 11 100 / 13 700 rpm，
> 以及交接文档里的 1855 / 2289 rpm，**都是错的**。错在把"一次换相"当成一个电周期，
> 又多除了一次 6。
>
> 正确关系：A 相上桥**每个电周期只导通一次**（120° 扇区），因此
> **相邻扇区起点的间隔就是电周期 Te**，不是换相步进。
> 机械转速 = 60 / (Te × 极对数)，极对数 = 7。
>
> 交叉验证（不依赖 C4）：C4 高电平占全程 **3.66 %**。
> 若 A 相每周期导通 240° 应为 6.67 %，若 120° 应为 3.33 %——实测 3.66 % 确认是 120°，
> 即每电周期一次，佐证"扇区间隔 = Te"。
>
> **这个修正很重要：11 700 rpm 不是"低速"。** 交接文档里
> "1855 rpm → 相 BEMF 仅 1.09 V → 分压后 90 mV → 掉进比较器死区" 这条推理
> 建立在错误转速上，按 11 700 rpm 计算 BEMF 约 6.9 V、分压后约 860 mV，
> 高出近 10 倍，**该推理已作废**。

结论（按证据强度）：

1. **换相结构本身正常**：120° 导通、连续 PWM、占空比 10 %、无异常关断，
   ENABLE 与 nFAULT 全程无异常。此前的"导通窗只占 17 %"、"A 相峰值低说明
   MOSFET 未开通"两个判断都是采样混叠造成的误判，已撤销。
2. **唯一稳定的差异是转速**：约 11 700 rpm vs 15 800 rpm（相差 35 %）。
3. 浮空窗内 **−5.6 V 的周期性凹陷 = 该相下桥体二极管导通续流**，
   说明换相时该相电流尚未归零，即**提前角偏大**：
   `advance = (commutation_interval >> 3) * advance_level`，当前
   `advance_level = 2` → 15°。
4. 该推断尚未验证，验证方法见 §7.8。

**另一个尚未解决的矛盾**：25.2 V × 10 % = 2.52 V 等效，1700 KV 理论空载约
4 280 rpm，而实测是 11 700 rpm（2.75 倍）。二者必有一个不准——要么 KV 不是
1700，要么 10 % 不是真正的 10 %。**在有可信转速源之前，不要用理论转速做推论。**


## 7.8 两个待跑的实验：提前角扫描与提高油门（2026-10-20 加入）

背景：IDRIVE 已经接到 DVDD（第 7 档，1000/2000 mA），**抖动没有任何变化**。
这排除了栅极驱动能力，也排除了"导通不足导致相电压抬不起来"这一类解释。
剩下两个最可疑的因素是**换相提前角**和**10 % 油门本身**。为此加了两个编译期
开关，改 Keil 的 Define 字段即可，不需要改代码。

### 关键前提：参数改了必须真的生效

EEPROM 只在"空白"或"内容与本构建期望值不同"时重写。原实现只比较版本号
`reserved_1`，忘改版本号就会出现**改了宏但不生效**的假象，A/B 结果全是假阴性。
现在 `benchSettingsMatch()` 逐字段比对 `advance_level`、`pwm_frequency`、
`startup_power`、`motor_kv` 等所有本模块拥有的字段，
**改任何 BENCH_* 宏都会自动重写 EEPROM**，不再依赖人工升版本号。

### 实验 A：提前角扫描（`DIRECT_APP_BENCH_ADVANCE_LEVEL`）

```text
DIRECT_APP_BENCH_ADVANCE_LEVEL=0   →  0°
DIRECT_APP_BENCH_ADVANCE_LEVEL=1   →  7.5°
DIRECT_APP_BENCH_ADVANCE_LEVEL=2   →  15°（AM32 默认，当前值）
DIRECT_APP_BENCH_ADVANCE_LEVEL=3   →  22.5°
```

每个取值编译一次、烧一次，记录三件事：

1. 起转后**抖动持续多久**（秒）；
2. **抖动时的输入电流**（mA）；
3. 是否还能进入流畅态。

判读：

| 观察 | 结论 |
|---|---|
| 某个角度抖动明显变短或消失 | 提前角是主因，取该值并继续找最优 |
| 0° 和 3° 都更差、2° 最好 | 15° 已接近最优，抖动另有原因 |
| 四个角度完全没差别 | **提前角不是原因**，转去查 §7.8 实验 B 和换相角标定 |

> 注意 `loadEEpromSettings()` 里有一条 `advance_level > 3 → 回到 2` 的钳位，
> 所以只能在 0..3 内扫；编译期 `#error` 会挡住越界值。

### 实验 B：把油门提到 15–20 %（`DIRECT_APP_BENCH_ALLOW_OVER_10PCT`）

这一步**同时**要改三个宏，缺一个就会被别的限幅静默吃掉：

```text
DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1
DIRECT_APP_BENCH_THROTTLE=423      ; 20 % 行程 -> 400/2000
BENCH_DUTY_CEILING=400             ; 上限同步放到 20 %
```

建议先试中间值 `THROTTLE=300`（13.9 %）、`CEILING=280`，再试 20 %。

**为什么必须一起改**（三个都会静默限幅，任一都会造成假阴性）：

| 限幅点 | 源码 | 不改会怎样 |
|---|---|---|
| `duty_cycle_setpoint` 钳位 | `bench_run.c` `BENCH_DUTY_CEILING` | 油门提上去也被砍回 200 |
| `startup_max_duty_cycle` | `input.c:410`，初值 **200** | `zero_crosses<30` 期间（**正是启动阶段**）砍回 10 % |
| 编译期 `#error` | `bench_run.c` | 不定义 opt-in 时直接编译失败 |

第三项在 `directAppBenchInit()` 里处理：仅在 opt-in 时把
`startup_max_duty_cycle` 抬到 `BENCH_DUTY_CEILING`。因为 `USE_STARTUP_BOOST`
对本 target 未定义，它不会自己变成 400。

判读：

| 观察 | 结论 |
|---|---|
| 油门一提高就**不再抖动**，直接顺畅起转 | 10 % 油门下的低速工况本身是触发条件（弱 BEMF / 低占空比） |
| 提高后**仍然抖动**，只是转速更高 | 抖动与占空比无关，回到提前角 / 换相角方向 |

### 安全边界

- 硬上限 20 %（`THROTTLE ≤ 430`、`CEILING ≤ 400`），编译期 `#error` 拦截；
- 5 A / 1 A 限流电源仍是唯一保护，**过流保护依然没有启用**；
- 20 % 时空载电流会明显高于 420 mA，**看着电流表上电**；
- 实验做完记得把 Define 改回默认（不定义这两个宏即为 247 / 200 / 15°）。

## 7.9 已编译好的变体（直接烧写，不用改工程）

> **本节已于 2026-11 重写，旧内容作废。** 旧版列的是 `adv0/adv1/adv3/thr15/thr20`
> 5 个变体，它们均已退役（定义仍保留在 `tools/build_variants.py`，镜像不在目录里）。
> 当前镜像清单、code 与 sha256 以 `bench-variants/manifest.json` 和
> `bench-variants/README.md` 为准，本文不再重复抄写（两处抄写正是上次漂移的原因）。
>
> 变体按自变量分三类：
>
> - `base` / `base_diag`：10 % 油门对照组；`base_diag` 额外开 115200 8N1 状态行。
> - `hs45*` / `hs90brake`：profile 模式（高 → 低 → 滑行/刹车），每个只改一个自变量
>   （HIGH/LOW/BRAKE 占空比、周期数、超速守卫）。
> - 已退役的提前角扫描（`adv0/adv1/adv3`）与占空比细扫（`d*`、`thr15/thr20`）、
>   软启动自检（`ss*`）、粗扫（`sweep*`）：结论已记录在 §7.10 及 `bench-variants/README.md`。
>
> 宏是否真的进了镜像，用**镜像字节比对**确认，不是只看 code 大小。
> 生成命令：`python3 tools/build_variants.py [变体名...]`（构建结束自动重算 manifest）。

### 已作废的仪表读数预期

旧版的「烧写后必须看 C4 高电平宽度」表（`base` 4.18 µs / `thr15` 6.2 µs / `thr20` 8.3 µs）
属于 `thr15/thr20` 实验，这两个变体已退役，表一并作废。
占空比非单调的结论见 §7.10，仍然有效。

重新生成：`python3 tools/build_variants.py`

## 7.10 实测结果：占空比非单调，存在工作窗口（2026-10-21）

用 §7.9 的变体实测，结论**推翻了"提高占空比能改善"的假设**：

| 指令占空比 | 结果 |
|---|---|
| **10 %**（200/2000） | 起转后约 1.8 s 抖动，之后自行恢复顺畅 |
| **11.2 – 15 %** | **一次连续转动，无抖动** |
| **20 %**（400/2000） | 大概率上电直接堵转；或更剧烈抖动；或抖动后触发保护；小概率恢复 |

同时确认：

- 20 % 堵转时**电源未进 CC**（1 A 限流电源）；
- **0°/7.5°/15°/22.5° 四个提前角全部测过，均无效果**；
- IDRIVE 已到第 7 档（1000/2000 mA），无效果。

### 由此得出的两个硬结论

1. **提前角不是 10 % 抖动的原因。** 15 % 顺畅时提前角仍是 15°，
   与 10 % 抖动时完全相同。若提前角偏大是根因，15 % 不该好。
2. **问题在开环启动阶段的换相盲区。** `RAMP_SPEED_STARTUP = 2`
   （每 20 kHz 拍 +2/2000），30→200 需 85 拍 ≈ 4.25 ms，30→400 需 185 拍 ≈ 9.25 ms。
   开环按时间换相而非按位置，扭矩越大错位越严重：
   10 % 错位有限可拉回、15 % 刚好、20 % 超过一步 → 堵转。

### 关于"堵转保护"

台架固件里 `stuck_rotor_protection = 0`、`stall_protection = 0`，
**AM32 的堵转保护是关闭的**（`input.c:236` 的 `allOff()` 分支永不执行）。
且固件**运行中完全不检查 nFAULT**，只在启动前查一次。

DRV8320H 的 VDS_OCP 门限最低 0.2 V，`tOCP_DEG` 固定 4 µs。
1 A 限流下 20 % 占空比时相电流峰值约 5 A，`5 A × 4 mΩ = 20 mV`，
**远低于 0.2 V，几乎不可能触发**。

因此"DRV8320 自动保护"这个判断**尚未证实**，需要用示波器区分
"电机真堵转"与"DRV8320 关断栅极"（测 GH_A 对 SHA）。

## 7.11 A 方案：软启动（起转用已知可用的占空比，闭环后再切目标）

针对 §7.10 的非单调现象。既然 11.2–15 % 能一次起转、20 % 会在**起步**失败，
就把"起步"和"运行"分成两个占空比。

### 机制

| 阶段 | 发布的油门 | 退出条件 |
|---|---|---|
| 0 起转 | `BENCH_SOFT_START_DUTY` | `running && !old_routine && zero_crosses > 30` 持续 `BENCH_SOFT_START_SETTLE_MS` |
| 1 闭环 | `DIRECT_APP_BENCH_THROTTLE` | 回落到阶段 0：`!running || old_routine` |

- 判据用 `old_routine`（AM32 在 `commutation_interval < 2000 µs` 时清它），
  这是本固件里最接近"闭环已建立"的信号；
- 只看 `zero_crosses` 不够——失步期间它也在涨；
- 稳定 120 ms（约 100 个电周期 @541 µs）才切目标，避开 1.8 s 抖动窗口；
- **回退用赋值而非钳位**：钳位只会抬不会降，目标→起转的回落会失效，
  一旦失步就会把大占空比留在原地，把电源拖进 CC。

### 变体

| 变体 | 起转 | 目标 | 用途 |
|---|---|---|---|
| `ss10hold` | 10.0 % | **10.0 %**（不变） | **自检**：软启动开着但目标=起转档，应一直转 |
| `ss15hold` | 14.9 % | **14.9 %**（不变） | **自检**：同上，窗口内 |
| `ss20` | 14.9 % | **20 %** | 主验证 |
| `ss20s10` | 10.0 % | **20 %** | 对照 |

> `ss10hold` / `ss15hold` 是**自检用例**：起转档 = 目标档，软启动机制应当完全无害，
> 电机应持续转动。如果这两个也会"转一下然后滑行停下"，那说明**软启动的
> 交接逻辑本身有问题**，后面所有 20 % 的结论都不能信。

### 一次已修复的实现错误（务必知道）

第一版把 `BENCH_SOFT_START_DUTY == 200` 特判成"使用目标油门"，理由是
"200 就是基准油门"。这在目标高于基准时完全错了：

```
ss20s10 要 10 % 起转  ->  实际拿到 423 (=20 %) 起转
```

结果 `ss20s10` 变成"20 % 起转 → 20 %"，与 `thr20` 等价，
**它本来要回答的那个问题根本没测到**。200 就是 10 %，
`benchDutyToThrottle(200)` 本来就返回正确值，特判是多余的。
现已删除，并加 AC-11 检查（用 `code_of()` 只扫代码、不扫注释）防止复发。

### 判读

| 结果 | 结论 |
|---|---|
| `ss10hold`/`ss15hold` 持续转动 | 交接逻辑正常，可以看 20 % 的用例 |
| `ss10hold`/`ss15hold` 也滑行停机 | **交接逻辑有 bug**，先修这个 |
| `ss20` 顺畅升到 20 % | 失败在**起步**，软启动就是解法 |
| `ss20` 仍堵转 | 20 % 本身有问题，与起步时序无关 |

### 重新编译

```fish
cd firmware/DirectApp
python3 tools/build_variants.py ss10hold ss15hold ss20 ss20s10
```

## 7.12 占空比扫描（`DIRECT_APP_BENCH_SWEEP`）

一次上电走完整个可用范围，省掉"每点烧一次"的循环。

### 参数

| 宏 | 默认 | 含义 |
|---|---|---|
| `DIRECT_APP_BENCH_SWEEP` | 0 | 打开扫描 |
| `BENCH_SWEEP_STEP_MS` | 1000 | 每步停留时间（下限 200 ms，编译期强制） |
| `BENCH_SWEEP_STEPS` | 8 | 分段数，1..32 |
| `BENCH_SWEEP_CYCLES` | 3 | 完整上+下循环次数；0 = 无限 |

范围固定为 **`BENCH_SOFT_START_DUTY`（10 %）→ `BENCH_DUTY_CEILING`（20 %）**。
两端都不放开：

- 下限用起转档而不是 0，因为更低时 AM32 根本起不来，扫那里只能得到"停转"；
- 上限受 `BENCH_DUTY_CEILING` 约束，那个 `#error` 是唯一挡在过流前面的东西。

### 8 段实际步进

| 段 | 油门 | 实际占空比 |
|---|---|---|
| 0 | 219 | 9.95 % |
| 1 | 244 | 11.20 % |
| 2 | 270 | 12.45 % |
| 3 | 295 | 13.70 % |
| 4 | 321 | 14.95 % |
| 5 | 346 | 16.20 % |
| 6 | 371 | 17.45 % |
| 7 | 397 | 18.70 % |
| 8 | 422 | 19.95 % |

下行经过同样的点，数值对称。

### 为什么先上后下

不只是"多扫一遍"：**上行过程中板子和电机在升温**。如果只上行，就分不清
"这个占空比不安全"和"这个占空比热了以后才不安全"。下行能把两者分开：

- 上行触发、下行不触发 → 热积累或锁存效应，不是占空比上限；
- 上下都触发 → 该占空比本身有问题。

### 状态灯读数

扫描构建里**不再有心跳灯**（两者会抢同一个引脚），改为按段闪：

- 短闪 N 次 = 当前是第 N-1 段（至少 1 次），之后的停顿分隔；
- 数字递增 = 上行，递减 = 下行；
- **常亮 = 扫描结束，桥已关闭**。

示波器看占空比更准，灯的用途只是避免"现在跑到哪一段了"的猜测。

### 结束时会发生什么

`BENCH_SWEEP_CYCLES` 用完（默认 3 轮 ≈ 48 s）后：

```
maskPhaseInterrupts(); running = 0; old_routine = 1;
duty_cycle = duty_cycle_setpoint = 0; allOff();
```

只把油门写成 0 不够——AM32 的换相定时器会继续跑，桥照样在开关。
所以必须同时停状态机、清 CCER。DRV8320 的 ENABLE 保持高，nFAULT 继续有效。

### 变体

| 变体 | 每步 | 循环 | 用途 |
|---|---|---|---|
| `sweep` | 1000 ms | 3 | 标准，共约 48 s |
| `sweepfast` | 400 ms | 1 | 快速定位，约 6.4 s |

### 与软启动的关系

扫描**忽略** `DIRECT_APP_BENCH_SOFT_START`：扫描自己拥有油门，
两者同时开会抢 `bench_active_throttle`。扫描的起点已经是起转档，
所以不需要软启动。

## 7.13 高速 / 高→低 / 刹车测试（`DIRECT_APP_BENCH_PROFILE`）

### 为什么需要新的 opt-in

90 % 占空比在 25.2 V 母线上是 **22.7 V 驱动**，空载转速可达 **3 万转以上**
（本机实测 12 000 rpm 对应 10 %）。而台架固件**没有过流、没有堵转、
没有过温动作**。所以放开到 90 % 要单独一个宏：

```text
DIRECT_APP_BENCH_ALLOW_OVER_10PCT=1
DIRECT_APP_BENCH_ALLOW_HIGH_SPEED=1
BENCH_DUTY_CEILING=<最高到 2000>
```

三个宏缺一不可，默认值全部不变（仍是 10 % / 上限 200）。

### 三相 profile

| 相位 | 默认占空比 | 默认时长 |
|---|---|---|
| HIGH | 45 %（900/2000） | 2000 ms |
| LOW | 10 %（200/2000） | 2000 ms |
| BRAKE | 75 % 刹车强度（1500） | 1500 ms |

循环 `BENCH_PROFILE_CYCLES` 次（默认 3，0 = 无限）。

**刹车不是普通的占空比。** `proportionalBrake()` 把三个低边全部打开、
高边关掉（`CCER1=0xCC, CCER2=0x0C`），然后靠 `SET_DUTY_CYCLE_ALL` 斩波，
即在"三相短接"和"悬空"之间按比例切换。AM32 只在 `input < 48` 时才走这条路，
台架从不降油门，所以必须显式进入。`BRAKE_DUTY=0` 时改为 `allOff()` 滑行。

### 三个变体

> **这三个变体已退役（2026-11）**，镜像不在 `bench-variants/` 里。
> 本节保留当时的实验设计与判读表；需要重跑时显式重建：
> `python3 tools/build_variants.py hs45coast hs45brake hs90brake`。
> 表里的超速保护阈值是当时的设定，后来已改为
> `hs45coast`/`hs45brake` = 20 µs、`hs90brake` = 0（见 §7.19）。

| 变体 | HIGH | 刹车 | 超速保护（当时） | 用途 |
|---|---|---|---|---|
| `hs45brake` | 45 % | 75 % 刹车 | >22 000 rpm 停 | 高→低 + 刹车 |
| `hs45coast` | 45 % | **滑行** | >22 000 rpm 停 | **对照**，测自然减速 |
| `hs90brake` | 90 % | 75 % 刹车 | >30 000 rpm 停 | 高速段 |

**`hs45coast` 不是可选项。** 没有自然滑行的减速曲线，
"刹车有效"这句话没有参照，无法判断。

### 判读

| 观察 | 结论 |
|---|---|
| `hs45coast` 与 `hs45brake` 减速时间接近 | 刹车没起作用 |
| `hs45brake` 明显更短且不报 nFAULT | 刹车正常 |
| 刹车窗口内 nFAULT 拉低 | 刹车电流过大或 VDS 触发 |
| 切到 LOW 时抖动/失步后恢复 | 高→低切换的换相问题，与刹车无关 |
| 切到 LOW 直接停转 | 高速下失去同步，AM32 退出闭环 |

### 两道运行时保护（新增）

**1. nFAULT 中止（`BENCH_STOP_ON_NFAULT`，默认开）**

之前固件**运行中完全不读 nFAULT**，只在上电时查一次。你实测到的
"nFAULT 变低、电机滑行、灯还在闪"就是这个状态：DRV8320 已经关断输出，
固件还在往里打栅极信号。现在一旦 nFAULT 低就 `benchStopMotor()` 并停止发布。

**2. 超速保护（`BENCH_MAX_SPEED_INTERVAL_US`）**

用 AM32 已有的 `commutation_interval`（换相间隔，µs）作判据，
低于阈值即停机。转速换算：

```
rpm = 60e6 / (interval_us × 7 × 6)
 65 us = 22 000 rpm
 48 us = 30 000 rpm
 36 us = 40 000 rpm
```

默认 0（关闭）。**当前镜像的实际取值以上表的 `build.txt` 为准，本节曾写错过：**

| 变体 | `BENCH_MAX_SPEED_INTERVAL_US` |
|---|---|
| `base` / `base_diag` | 0（关） |
| `hs45noguard` / `hs45hold` | 0（关，就是这两份镜像的变量） |
| `hs45coast` / `hs45brake` | 20 |
| `hs90brake` | 0（关，见 §7.19） |

早期版本曾把 `hs45*` 设为 65、`hs90brake` 设为 48，两者都已因误触发而修改；
经过见 §7.16 与 §7.19。

### 电源

**1 A 限流下 90 % 没有意义**——一加速就进 CC，测到的不是 90 % 的真实行为。
建议换 5 A 或直接用 4S/6S 电池。

## 7.14 复位原因指示（排查"提示音循环"用）

### 背景：我上一次的诊断是错的

观察到"上电提示-解锁提示-上电提示-解锁提示…"循环，我判断是看门狗复位，
理由是 `playInputTune()` 300 ms > WDT 157 ms。**这个 157 ms 算错了。**

手册 8.1.1 的公式是：

```
溢出时间 = 12 × 32768 × 2^(WDT_PS+1) / SYSclk
```

注意指数是 **WDT_PS+1**，不是 WDT_PS。`WDT_PS = 4` 时：

| WDT_PS | 2^(PS+1) | @40 MHz |
|---|---|---|
| 2 | 8 | 78.6 ms |
| **4** | **32** | **314.6 ms** |

**314.6 ms > 300 ms，所以 `playInputTune()` 本来就能跑完，看门狗不会打断它。**
那次给 `sounds.c` 加的喂狗是无害的，但**不是修复**。循环另有原因。

> **解锁音默认关闭（2026-10-21 晚）。** `DIRECT_APP_BENCH_ARM_TONE` 默认 0，
> 省掉每次启动前 300 ms 的静默。上电音已足够确认板子活着，状态由灯表示。
> 想要 AM32 那样的解锁确认音，在 Keil Define 里加
> `DIRECT_APP_BENCH_ARM_TONE=1`。

> **灯码默认关闭（2026-10-21 晚）。** 它要 5.2–7.6 秒，每次上电都付这个
> 代价太重。现在默认 `DIRECT_APP_BENCH_RESET_BEACON=0`：只清 RSTFLAG、
> 不闪灯，上电约 0.9 秒就起转。怀疑复位时在 Keil Define 里加
> `DIRECT_APP_BENCH_RESET_BEACON=1` 再看灯码。

### 现在改用直接证据：读 RSTFLAG

不再猜。`RSTFLAG` 在 XFR `7EFE99H`，`main()` 在 `initAfterReset()` 与
`directAppInit()` 之后、`initCorePeripherals()` 之前读一次（此时中断还没开），
然后用状态灯报出来。

**编码：第 N 位就闪 N+1 次**，位与位之间固定 600 ms 间隔。

| 位 | 闪烁次数 | 含义 |
|---|---|---|
| bit0 EXRSTF | **1 次** | 外部复位脚 |
| bit1 ROMOVF | **2 次** | ROM 溢出 / 非法取指 |
| bit2 SWRSTF | **3 次** | 软件复位 |
| bit3 **WDTRSTF** | **4 次** | **看门狗溢出** |
| bit4 **LVDRSTF** | **5 次** | **低压复位** |

> 第一版编码是"置位就闪 3 次"，结果两个相邻位置位时连成一串"六下"，
> 无法分辨是哪两位。台架实测第一轮报"三下-三下"、之后报"六下"，
> 恰好暴露了这个歧义。改成按位计数后，每个位都有唯一闪数。

读完即清零（写 1 清除），所以每次上电只报本次原因。

### 判读

| 观察 | 结论 |
|---|---|
| 只有 **4 下** | 看门狗复位 → 找哪段代码超过 314 ms |
| 只有 **5 下** | 低压复位 → 电源/母线跌落，与固件无关 |
| **4 下 + 5 下**（两组） | 看门狗 + 低压同时，优先查电源 |
| 只有 3 下 | 软件复位 → 找 `IAP_CONTR` 写入 |
| 只有 2 下 | 取指越界 → 代码/中断向量问题 |
| 1 下 | 外部复位脚被拉低 |
| 完全不闪 | 不是复位，是软件循环 |

> 注意 **LVDRSTF 上电默认就是 1**（手册 8.1.4），所以第一次上电几乎必然
> 含 bit4。之后的复位如果只有 bit3，那才是真正的看门狗。

## 7.15 提示音循环的真正根因：`signaltimeout` 软件复位

### 灯码给出的答案

台架实测（新编码）：`三下-四下` = `SWRSTF(bit2) + WDTRSTF(bit3)`。

**SWRSTF 是软件复位**，不是看门狗自己溢出。顺着找，`main.c` 里有两处
`NVIC_SystemReset()`，都由 `signaltimeout` 触发：

```c
/* tenKhzRoutine() 末尾，无条件自增 */
signaltimeout++;

/* 主循环 */
if (signaltimeout > (LOOP_FREQUENCY_HZ >> 1)) {   // 0.5 s，armed
    if (armed) { ... NVIC_SystemReset(); }
}
if (signaltimeout > LOOP_FREQUENCY_HZ << 1) {     // 2 s，not armed
    ... NVIC_SystemReset();
}
```

20 kHz 下 `signaltimeout` 每 50 µs 加 1，**0.5 秒就到 10000**。
AM32 的设计是"armed 状态下收不到油门信号就复位"。

台架没有接收机，靠 `directAppBenchTick()` 每拍把 `signaltimeout = 0` 压住。
但原来的实现有个漏洞：

```c
if (bench_stopped) {
    return;          /* 提前返回，不再清零 */
}
```

**一旦停机就不再清零 → 0.5 秒后必然软件复位。** 而 nFAULT 检查
（`BENCH_STOP_ON_NFAULT` 默认开）只要有一个毛刺就会进入这个状态。
这正好解释"解锁音之后约半秒复位"。

### 修复（三处，缺一不可）

**1. `signaltimeout` 软件复位**

两处 `NVIC_SystemReset()` 都用 `#if DIRECT_APP_BENCH_RUN` 排除，
台架只释放桥、保持停止，**永不复位**：

```c
#if DIRECT_APP_BENCH_RUN
    allOff();
    armed = 0; input = 0; inputSet = 0;
    signaltimeout = 0;          /* 继续压住超时 */
    SET_DUTY_CYCLE_ALL(0);
#else
    ... NVIC_SystemReset();
#endif
```

`bench_stopped` 的提前返回也补上了 `signaltimeout = 0`。

**2. 灯码编码改成按位计数**

第一版"置位就闪 3 次"，两个相邻位置位时连成一串"六下"，
无法分辨是哪两位。改成**第 N 位闪 N+1 次**，位间 600 ms。

**3. guard 必须在驱动使能之后才生效**

这一条是修完前两条之后才暴露的：**电机完全不转**。

`bench_ready` 在 `directAppBenchEnsureSettings()`（main.c:376）就置 1，
而 `directAppEnableDriver()` 在 main.c:472 才把 ENABLE 拉高。
中间这段时间 DRV8320 还在 sleep，**nFAULT 不是可靠的"无故障"指示**，
nFAULT guard 在第一拍就锁死，电机永远不转。

改用独立标志 `bench_started`，只在 `directAppBenchInit()` 全部完成后置位。
不用"油门==0"判据，因为扫描模式起始油门非零。

### 现在可用的诊断灯码

| 现象 | 含义 |
|---|---|
| 复位后按位闪（1/2/3/4/5 下） | 上次复位原因，见上表 |
| **慢闪 5 次后熄灭** | `directAppEnableDriver()` 唤醒时 nFAULT 就低，桥被拒绝使能 |
| 正常转动 | 桥已使能、起转成功 |

第二条是这次新加的：`directAppEnableDriver()` 在 2 ms 唤醒后若 nFAULT 仍低，
会静默退回安全态，**没有任何其他可见症状**。不报出来就会误判成"固件卡死"。

> **为什么不干脆关掉 nFAULT 检查**：那会把"驱动器已关断"这个真实故障
> 藏起来。正确做法是让停机**保持停机**，而不是停机后自杀。

### 附带结论

之前对看门狗周期算错过一次（157 ms，实际 314.6 ms），
那次给 `sounds.c` 加的喂狗**不是修复**，但保留无害（3 段各喂一次，
符合"每段不超过周期"的原则）。

## 7.16 profile 高速模式"猛转一下即停"的排查（2026-10-21）

### 现象

`base`（10 %、无 profile）正常转动；`hs45coast` / `hs45brake` / `hs90brake`
都是**上电猛转一下就滑行停止**，且 **nFAULT 保持高**。

nFAULT 高是决定性线索：DRV8320 没有关断，是**软件把桥关了**。
而软件里能永久停机的只有 `benchStopMotor()`，调用点有三处：
nFAULT 守卫（已排除）、超速守卫、`bench_profile_done`。

### 根因：超速守卫阈值算错了

守卫用 `commutation_interval`（换相间隔，µs）判断转速：

```
rpm = 60e6 / (interval_us × 6 × 极对数) = 60e6 / (interval × 42)
```

问题在于**阈值建立在未校准的 KV 上**：

| 占空比 | 铭牌 1750KV | 按实测 10 %=12 000 rpm 外推 |
|---|---|---|
| 10 % | 4 284 rpm / 333 µs | 12 000 rpm / **119 µs** |
| 20 % | 8 568 rpm / 167 µs | 24 000 rpm / **59.5 µs** |
| 45 % | 19 278 rpm / 74 µs | 54 000 rpm / **26.5 µs** |
| 90 % | 38 556 rpm / 37 µs | 108 000 rpm / 13 µs |

原守卫 `hs45*` 设 **65 µs**（= 22 000 rpm）：

- 按铭牌算，45 % 是 74 µs，只有 12 % 余量；
- 按**实测**算，**20 % 就已经是 59.5 µs，直接触发**。

也就是说：**这个守卫在远低于被测试占空比的地方就会停机。**
`base` 之所以正常，只是因为它没设守卫（默认 0）。

### 第二个缺陷：无去抖

```c
if (running && !old_routine && commutation_interval != 0 &&
    commutation_interval < BENCH_MAX_SPEED_INTERVAL_US) {
    benchStopMotor();   /* 一次采样就永久停机 */
    bench_stopped = 1;
}
```

`commutation_interval` 是 IIR 滤波值，高占空比下 dv/dt 大、
`filter_level` 只有 3，**一次误检的零交叉就能让它瞬间塌到很小的值**，
然后永久锁死（`bench_stopped` 没有清除路径）。

### 第三个缺陷：`benchEndBrake()` 让电机无法重启

```c
zero_crosses = 0;
old_routine = 1;      /* ← 错 */
```

`input.c` 只在 `running == 0 && !old_routine` 时才调用 `startMotor()`。
`old_routine` 保持 1，`setInput()` 仍会把 `running` 置 1，但
**不装 TMR0、不使能比较器** —— 一个"在运行"却没有换相源的电机。
之后只有 45 ms 超时偶尔踹一下，永远回不到闭环。

修复：清 `old_routine` 并把 `running` 置 0，让下一次 `setInput()`
走正常的起转路径（`allOff()` → `startMotor()` → `running = 1`）。

### 修复

1. 守卫加去抖：连续 `BENCH_OVERSPEED_DEBOUNCE_TICKS`（默认 200 = 10 ms）
   满足才停机；
2. 守卫阈值按实测转速重设：`hs45coast`/`hs45brake` 用 **20 µs**（≈71 000 rpm，
   45 % 下不可能误触发）；`hs90brake` 当时用 12 µs，后来在 §7.19 进一步关闭为 0。
   `hs45noguard`/`hs45hold` 从一开始就是 0（就是它们的自变量）。
3. `benchEndBrake()` 改为可重启状态。

### 新增的两个诊断镜像

| 变体 | 用途 |
|---|---|
| `hs45noguard` | **守卫关闭**，其余同 `hs45coast`。若它能跑满 profile，则守卫就是根因 |
| `hs45hold` | HIGH 和 LOW 都是 45 %，无守卫。用于区分"45 % 起不来"与"45 %→10 % 切换失败" |

### 仍未排除的可能

即使守卫关掉，45 % 也可能因为**起转即 45 %** 而失步（`base` 是 10 % 起转，
profile 第一个 tick 就是 45 %）。如果 `hs45hold` 也失败，下一步应给 profile
加起转级（软启动状态机已存在，profile 分支只是没用它）。

另外 **1 A 限流下 45 %/90 % 的观测不可信**，需要 5 A 或电池。

## 7.17 刹车"偶尔刹不住"与"刹住后弹跳"（2026-10-21）

`hs90brake` 已能跑完整 profile，但刹车有两个具体问题：
**偶尔刹不住车滑行**、**刹住一会儿后重新弹跳**。

### 刹不住：刹车值被下一拍覆盖

`benchStartBrake()` 原来只在**进入刹车相位时调用一次**，但
`main.c` 每个 20 kHz tick 都会重算并写入比较值：

```c
/* main.c:305-311 */
if ((armed && running) && input > 47) {
    adjusted_duty_cycle = ((duty_cycle * pwm_arr) / 2000) + 1;
} else {
    if (prop_brake_active) {
        adjusted_duty_cycle = PWM_MAX_ARR - ((prop_brake_duty_cycle * pwm_arr) / 2000) + 1;
    } else {
        adjusted_duty_cycle = ((duty_cycle * pwm_arr) / 2000);
    }
}
SET_DUTY_CYCLE_ALL(adjusted_duty_cycle);
```

而 `prop_brake_active` 之前**从未被置 1**，所以它走最后一条分支，
用普通 `duty_cycle` 覆盖掉刹车值 —— 刹车只维持了约 50 µs。

修复：`benchStartBrake()` 设 `prop_brake_active = 1` 和
`prop_brake_duty_cycle`，并新增 `benchHoldBrake()` **每拍重设比较值**。

> `prop_brake_active = 1` 还顺带阻止了 `commutate()` 重新应用
> `comStep[]`（`commutate.c:114-116`），否则六步 CCER 会盖掉刹车 CCER。

### 弹跳 / 回转：刹车结束后立刻重启

刹车结束时 `running` 被清 0，下一次 `setInput()` 调 `startMotor()`：

```c
void startMotor(void) {
    commutate();
    commutation_interval = 10000;   /* 重置为慢速 */
    SET_INTERVAL_TIMER_COUNT(5000);
    running = 1;
}
```

而 `input.c:307` 又把 `last_duty_cycle = min_startup_duty`（120）。
于是**转子还在转的时候就被重新踹一脚**，这就是"弹跳"和"回转"。

**500 ms 的 settle 不够。** 无桨 5 寸转子的自由滑行时间常数约 1–2 s：

| 滑行时间 | τ=1s 剩余 | τ=2s 剩余 |
|---|---|---|
| 0.5 s | 61 % | 78 % |
| 1.0 s | 37 % | 61 % |
| 2.0 s | 14 % | 37 % |

90 % 高速下，500 ms 后仍有 60–80 % 转速，`startMotor()` 按 10000 µs
开环从第 0 步强推，与转子实际位置严重不符 → 回转。

**不能用"等转速降下来"来判断**：桥悬空时 AM32 不再更新
`commutation_interval`，而停转的转子根本没有间隔，等待循环永不结束。
所以只能给一个足够长的固定滑行。

修复：settle 默认改为 **2000 ms**，并把 `benchEndBrake()` 里的
`(*comStep[step])()` 换成 `allOff()`——前者会在滑行中途给一相通电，
本身就是一次力矩脉冲（弹跳的另一个来源）。

相位表：

| 相位 | 内容 |
|---|---|
| 0 | HIGH 驱动 |
| 1 | LOW 驱动 |
| 2 | 刹车 / 滑行 |
| 3 | **settle 滑行 2000 ms** |

`benchEndBrake()` 在进入相位 3 时调用（释放刹车但不驱动），
相位 3 期间 `input = 0`，不会触发 `startMotor()`。

### 现在的相位表

| 相位 | 时长 | 桥状态 |
|---|---|---|
| 0 HIGH | 2000 ms | 六步驱动 |
| 1 LOW | 2000 ms | 六步驱动 |
| 2 BRAKE | 1500 ms | 低边斩波（或滑行） |
| 3 SETTLE | **2000 ms** | 悬空 |

### 判读

| 观察 | 含义 |
|---|---|
| 刹车能稳定停住且不弹跳 | 正常 |
| 仍偶尔刹不住 | `BRAKE_DUTY` 偏低，或电源进入 CC 导致母线跌落 |
| 刹车后仍弹跳 | settle 仍不够，继续调大 `BENCH_PROFILE_SETTLE_MS`（当前 2000 ms） |
| 刹车时 nFAULT 拉低 | 刹车电流过大，超过 VDS 门限（R19 悬空 = 0.60 V） |

## 7.18 缓启动：解决启动即触发电源过流（2026-10-21）

### 现象与原因

profile 镜像一上电就触发**电源过流保护**，电机还没转起来。

原因是 profile 的**第一个 tick 就发布 HIGH 油门**（45 % 或 90 %）。
AM32 自带的斜坡救不了：

```c
#define RAMP_SPEED_STARTUP 2   /* 每 20 kHz tick 只允许 +2/2000 */
```

30 → 1800 只需 **885 tick ≈ 44 ms**。对限流电源来说，这就是一个阶跃。

### 修复：在"发布的油门"上做斜坡

不是改 `duty_cycle`（那会和 AM32 自己的斜坡打架），而是让台架发布的
**油门值**从 `BENCH_PROFILE_START_DUTY` 线性爬到相位目标：

| 宏 | 默认 | 含义 |
|---|---|---|
| `BENCH_PROFILE_START_DUTY` | 200（10 %） | 爬升起点 |
| `BENCH_PROFILE_RAMP_MS` | 1500 | 爬升时长 |

45 % 目标（1500 ms）：

| 时间 | 占空比 |
|---|---|
| 0 ms | 10.0 % |
| 250 ms | 15.8 % |
| 500 ms | 21.6 % |
| 1000 ms | 33.3 % |
| 1500 ms | 45.0 % |

90 % 目标用 **4000 ms** 爬升（变体里单独设），
因为 10 %→90 % 的跨度大，1500 ms 仍然太陡。

### 每次重驱动都会重新爬升

刹车后再驱动，冲击和第一次启动一样。所以进入相位 0/1 时
`bench_ramp_steps` 会清零重来。

### 注意：爬升起点要落在可起转窗口内

`BENCH_PROFILE_START_DUTY` 默认 200（10 %）。但实测 10 % 起转会抖 1.8 s，
11.2–15 % 才能一次起转。如果启动仍然困难，把它改成 **298（14.9 %）**：

```text
BENCH_PROFILE_START_DUTY=298
```

代价是爬升起点更高，启动瞬间电流略大，但比"起不来"好。

### 相位表（含缓启动）

| 相位 | 时长 | 内容 |
|---|---|---|
| 0 HIGH | 2000 ms | 从 10 % 爬升到 45 %（前 1500 ms） |
| 1 LOW | 2000 ms | 从 10 % 爬升到 10 %（等于不变） |
| 2 BRAKE | 1500 ms | 低边斩波 |
| 3 SETTLE | 2000 ms | 悬空 |

## 7.19 90 % 的"电调侧保护"：R19 不需要改（2026-10-21）

### 结论先说

**VDS_OCP 不可能触发，改 R19 到任何档位都没有意义。**
90 % 的保护另有来源，见下方判断表。

### 依据：查到了 MOSFET 实际型号

网表：`NCEP6090AGU`（DFN5X6-8L，60 V / 90 A）

| 参数 | 值 |
|---|---|
| Rds(on) @ VGS=10V | **2.8 mΩ typ / 3.5 mΩ max** |

按此计算 VDS_OCP 的**实际触发电流**：

| VDS 档位 | 触发电流(typ) | 触发电流(max) |
|---|---|---|
| 0.06 V（接 AGND） | 21 A | 17 A |
| 0.13 V（18 kΩ 接地） | 46 A | 37 A |
| 0.26 V（75 kΩ 接地） | 93 A | 74 A |
| **0.60 V（悬空，当前）** | **214 A** | **171 A** |
| 1.13 V（75 kΩ 接 DVDD） | 404 A | 323 A |

而实际相电流（母线限流 1 A）：

| 占空比 | 相电流 | VDS |
|---|---|---|
| 10 % | ~10 A | 28 mV |
| 45 % | ~2.2 A | 6.2 mV |
| **90 %** | **~1.1 A** | **3.1 mV** |

**90 % 时 VDS 只有 3.1 mV，连最低档 0.06 V 都要 21 A。差约 20 倍。**

所以 R19 保持悬空（0.60 V）即可，这是最安全的合理值。

### 顺带确认电荷泵元件正确

| 元件 | 值 | 数据手册要求 | 判定 |
|---|---|---|---|
| C18（CPH-CPL 飞跨） | 47 nF | 47 nF | ✓ |
| C20（VCP-VM 储能） | 1 µF | 1 µF | ✓ |

### 真正的原因：超速守卫阈值仍会误触发

`hs90brake` 原来设 12 µs。两个模型给出的 90 % 转速完全不同：

| 模型 | 90 % 转速 | 换相间隔 | 12 µs 守卫 |
|---|---|---|---|
| 铭牌 1700 KV | 38 556 rpm | 37 µs | 安全 |
| **实测 10 %=12 000 rpm 外推（≈4760 KV）** | **107 957 rpm** | **13 µs** | **几乎必触发** |

10 % 实测 12 000 rpm 是硬数据，比铭牌可靠。所以 12 µs 正好压在
90 % 的工作点上。

**已把 `hs90brake` 的守卫关闭（`BENCH_MAX_SPEED_INTERVAL_US=0`）。**

45 % 的守卫保留 20 µs：实测模型下 45 % 是 26.5 µs，还有 32 % 余量，
且 `hs45brake` 已实测稳定，说明它没有误触发。

### 如何区分"固件守卫"与"DRV8320 保护"

烧 `hs90brake` 看停机瞬间的**状态灯**：

| 现象 | 结论 |
|---|---|
| **灯常亮不闪** | 固件守卫（`bench_stopped` 锁存），不是硬件保护 |
| 灯继续正常 | DRV8320 保护，或电机失步 |
| nFAULT 变低 | DRV8320 报故障 |

VDS 已排除，若确认是 DRV8320，只剩：

| 保护 | 阈值 | 可能性 |
|---|---|---|
| VM 欠压 | 5.4–5.8 V | 低（未进 CC，母线应稳） |
| **CPUV 电荷泵** | VCP 跌到 VM+2.8 V | **中**：90 % 时低边导通仅 4.17 µs，自举充电窗口小 |
| GVDD 欠压 | — | 中 |
| 过温 | 150–185 °C | 低（短时） |

CPUV 要实测：示波器看 **VCP 对 VM**，正常应为 +11 V。

### 安全提醒

守卫关掉后，90 % 失控只剩电源限流和转子机械强度。
**超速是电压驱动的，电源限流管不住超速。**
90 % 测试时人必须在场，听到异响立即断电。

如需保守守卫，可设 9 µs（≈142 000 rpm，1.5 倍安全系数），
只在明显超速时触发，不影响正常 90 % 运行。

## 8. 已知风险（务必先读）

1. **B2 时钟未实测**：如果实际主频不是 40 MHz，24 kHz PWM、1 µs 时间基、
   换相间隔全部按比例偏。开环仍可能转，但闭环门槛（2000 µs）会跟着漂。
2. **比较器过零时序未标定**：`CMPCR2=41` 的数字滤波延迟、`CMPIF` 置位时机、
   中断入口延迟都没测过。闭环能“进”不代表换相角对。
3. **逐相 CMP+ 映射未确认**：B1 只证明“至少一相能看到反电动势”。若映射错，
   表现为起转后抖动、异响、电流飙升。
4. **20 kHz 主环耗时未实测**：README §4.1.3(f) 估计 8–50 µs，可能贴近 50 µs 上限。
   本构建又加了一次 `setInput()`（每 10 拍），会进一步抬高最坏耗时。
5. **中断优先级嵌套的栈**：EDATA 栈 256 B，TMR0(级 3)/CMP(级 2)/TMR4(最低)
   嵌套后未做过压力测试。
6. **IAP 首次写 flash**：`saveEEpromSettings()` 的地址校验是静态确认的，
   真实器件上的写入行为第一次验证就在这次上电。

---

## 9. 构建记录

```fish
set UV4 /home/Sighthesia/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe
WINEPREFIX=/home/Sighthesia/.local/share/c251-wine wine "$UV4" \
    -r AI8051U_DirectApp.uvproj -t BenchRun -j0 -o /tmp/opencode/build_bench.log
```

本机（Linux + Wine）可直接编译，不需要 Windows。`fixme:` 开头的输出是 Wine 噪声，
只看 `Program Size:` 和 `Error(s)` 两行。

| target | 结果 | Program Size |
|---|---|---|
| `DirectApp`（默认，回归） | `0 Error(s), 118 Warning(s)` | `data=26.7 edata+hdata=858 xdata=412 const=2522 **code=14183**` |
| `BenchRun`（`base`，10 %） | `0 Error(s), 126 Warning(s)` | `data=26.7 edata+hdata=880 xdata=412 const=2604 **code=15462**` |
| `BenchRun`（`base_diag`） | `0 Error(s), 130 Warning(s)` | `data=26.7 edata+hdata=899 xdata=412 const=3017 **code=16668**` |

> **这两行必须自己重编一次再读，不要抄 `Objects/BenchRun/*.build_log.htm`。**
> 那个日志是**最后一次** `BenchRun` 构建的结果，而 `build_variants.py` 会把不同
> Define 的变体依次编到同一个 `Objects/BenchRun` 目录，所以日志记录的是**最后一个
> 变体**，不是你要的那个。2026-11 就因此把 `d275` 的 `15508 / 124` 当成了
> `BenchRun` 的记录值（正确的 `base` 是 `15462 / 126`）。
> 变体的真实数字一律看 `bench-variants/<变体>/build.txt`，它与 hex 由同一次
> 构建写出。
>
> 下面保留的历史增量叙事只用于说明各次改动的**相对代价**，绝对值不要与上表相加：
>
> - 2026-10-21 加入解锁三连音（`DIRECT_APP_BENCH_ARM_TONE`，调用 `playInputTune()`）：
>   `BenchRun` code 15237 → 15271（+34 字节），引用 `sounds.c` 的 `?PR?PLAYINPUTTUNE`。
>   `DirectApp` 不变（`bench_run.c` 整体被编译排除）。
> - 更早的 2026-10-20：`BenchRun` 由 14732 增至 15237（+505 字节），来自
>   `benchSettingsMatch()` 的逐字段比对。

`BenchRun` 的 map 关键项：

| 检查 | 实测 |
|---|---|
| 复位向量 | `FF0000` → `?C_C51STARTUP` |
| 中断向量 | `?PR?IV?1`(TMR0)、`?PR?IV?20`(TMR4)、`?PR?IV?21`(CMP @ `FF00ABH`) |
| 向量 41 | **不存在** |
| 台架符号 | `DIRECTAPPBENCH{TICK,INIT,RELEASEPWM,ENSURESETTINGS}?_?BENCH_RUN` 均在 CODE 段 |

`python3 firmware/DirectApp/tools/verify_direct_app.py`：**201 checks, 0 failure(s), 4 warning(s)**。
校验脚本新增两条针对本构建的规则：

- 默认 `DirectApp` target 的 `Define` 必须**为空**；
- 若存在台架 target，它必须**同时**带 `BENCH_RUN=1` + `ACK=1` + B2..B5 全 `=1`。
