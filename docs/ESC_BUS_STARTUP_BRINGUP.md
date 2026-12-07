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

## 6. 下一步

1. **先确认飞控的 bench 窗口真的开了**：订阅 STATUSTEXT 看是否打印
   `ESC Bus: bench window 60s`；同时确认载荷里 `thr[BNOD-1]` 是否真的等于
   `BTHR`。最近一轮实测：`armed_cmd=1` 而 **throttle 字节=0**，说明问题在
   飞控侧载荷，不在电调状态机。
2. 窗口确认后再回到换相：目标是让 `old_routine` 由 1 转 0（判据：
   `zero_crosses` 增长、erpm 单调上升、TEL 门自动放开）。
3. 闭环跑通后：采 `throttle,V,I,rpm` → `sim/propulsion_model.py:calibrate_from_bench_csv()`
   → 在线标定 `voltage_divider / mv_per_amp / current_offset` → 开 `current_limit`。
