# 串口调试：协议与用法

`base_diag` 镜像通过 P3.1 输出诊断流，用串口替代灯码。
**为什么这样设计、哪些事做不到**见 `SERIAL_DEBUG_RATIONALE.md`；本文件只讲怎么用。

---

## 1. 接线

| 排针（U4 = ESC1，U8 = ESC2） | 网络 | 适配器 |
|---|---|---|
| 2 | GND | GND |
| 4 | TXD（P3.1） | **RX** |
| 3 | RXD（P3.0） | 本版本不接收，可留空 |
| 1 | 5V | **留空，不要接** |

适配器 RX 需 5 V 耐压。**波特率 230400 8N1**。

> 与 ISP 烧录共用同一对脚：烧录时适配器 TX 必须接（双向），运行时只需 RX。
> 详见 `docs/FLASHING.md`。

---

## 2. 使用

```fish
# 烧诊断镜像
python3 tools/flash/stcgal_flash.py --image base_diag --run

# 解码（Ctrl-C 停止）
python3 tools/dbg/decode_frames.py --port /dev/ttyUSB0

# 只看帧，不显示文本行
python3 tools/dbg/decode_frames.py --port /dev/ttyUSB0 --no-text

# 解码已保存的抓包
python3 tools/dbg/decode_frames.py --file capture.bin
```

输出示例：

```
    zc     ci     wt    sp    dc  start    com    cmp     t0   nl step eno c1 c2 bkr  flags
  | BENCHDIAG base10 230400 8N1 TX=P3.1 binary v1
  | stage=periph enable=1 nfault=1
    12   1500     40   200   198      1     37     44     91    2    3  3F 81 00 88  RS-AN-F
```

`flags` 七位，`-` 表示该位为 0：

| 位 | 字符 | 含义 |
|---|---|---|
| 0 | `R` | `bench_ready`，设置页可用 |
| 1 | `S` | `bench_started`，已武装 |
| 2 | `X` | `bench_stopped`，被守卫停过 |
| 3 | `A` | `armed` |
| 4 | `N` | `running`，换相在跑 |
| 5 | `O` | `old_routine`，仍在开环轮询路径 |
| 6 | `F` | nFAULT 已释放（小写 `f` = 正在拉低） |

---

## 3. 帧格式

33 字节定长，小端。

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 2 | 魔数 `0xA5 0xC3` |
| 2 | 1 | 版本（当前 1） |
| 3 | 1 | flags，见上表 |
| 4 | 1 | `step + 1` |
| 5 | 1 | `PWMA_ENO` |
| 6 | 1 | `PWMA_CCER1` |
| 7 | 1 | `PWMA_CCER2` |
| 8 | 1 | `PWMA_BKR` |
| 9 | 1 | 停止原因 |
| 10 | 2 | `zero_crosses` |
| 12 | 2 | `commutation_interval`（µs） |
| 14 | 2 | `waitTime` |
| 16 | 2 | `duty_cycle_setpoint` |
| 18 | 2 | `duty_cycle` |
| 20 | 2 | `startMotor` 计数 |
| 22 | 2 | `commutate` 计数 |
| 24 | 2 | 比较器 ISR 计数 |
| 26 | 2 | TMR0 ISR 计数 |
| 28 | 2 | nFAULT 最长连续低电平（tick） |
| 30 | 2 | 保留，0 |
| 32 | 1 | CRC-8（poly `0x07`，seed 0）覆盖字节 0–31 |

**魔数为什么是 `0xA5 0xC3`**：两个字节都不能是可见 ASCII。
第一版用 `0xA5 0x5A`，而 `0x5A` 是 `'Z'`，解码器「可打印即文本」的判据把魔数
第二字节当成文本吃掉，整帧静默丢失。而且帧正文里 16 位计数器很常见落在
`0x20–0x7E`，所以**不能靠可打印性区分文本和帧**，只能靠「以魔数开头 + 定长」。
`verify_direct_app.py` 的 `S-01` 检查守护这一点。

---

## 4. 时序约束（重要）

| 数字 | 值 |
|---|---|
| 230400 下 1 字节 | 43.0 µs（占 50 µs 周期的 86%）|
| 一帧 33 字节 | 1.4 ms |
| 20 kHz 主环周期 | 50 µs |
| 上报间隔 | 约 0.5 s |

**发送只在主循环（前台）进行，绝不在中断里。** 43 µs 已占 20 kHz 周期的 86%，
放进 ISR 会直接破坏控制环。`S-01` 检查 `interruptRoutine` /
`PeriodElapsedCallback` / `tenKhzRoutine` 里不得出现 `SBUF` 或 `bench_diag_putc`。

每帧 1.4 ms 的前台阻塞，就是上报间隔取 ~0.5 s 而不是更快的原因。

---

## 5. 文本模式

`BENCH_DIAG_TEXT_MODE=1` 恢复原来的文本行：

```fish
# 临时构建
cd firmware/DirectApp
python3 tools/build_variants.py   # 或在 Keil Define 加 BENCH_DIAG_TEXT_MODE=1
```

保留文本模式是因为 `BENCHRUN.md` 与 `bench-variants/README.md` 的台架记录引用了
文本格式，格式消失会让那些记录无法复现。二进制模式默认，因为省约 1.1 kB code
且主机端无需解析。

---

## 6. 做不到的事

| 能力 | 状态 | 原因 |
|---|---|---|
| 读任意变量 | ❌ 本版本未实现 | 需要 RX 命令通道；当前只有 TX |
| 断点 / 单步 / halt | ❌ 不可能 | 无硬件调试单元 |
| PC 采样 trace | ❌ 不可能 | C251 的 `USING(n)` 使栈偏移无法静态确定 |
| 暂停后继续 | ❌ 危险 | PWM 运行时停机有半桥直通风险，见 `SERIAL_DEBUG_RATIONALE.md` §4 |

**当前版本只有 TX（单向观测）。** 帧里的 `step`/`ci`/`zc`/`com`/`cmp`/`t0`
足以定位「开环起转后闭环为何失步」这类问题，但无法在运行时改参数。

RX 命令通道（读内存 + `.map` 符号解析）是下一阶段的工作，见
`SERIAL_DEBUG_RATIONALE.md` §5 的设计原则。

---

## 7. 已知未验证

- 230400 在长导线 / 劣质适配器上的误码率（帧有 CRC，错了会报，不会静默）
- 电机运行时的实际上报间隔（前台会被 20 kHz 中断频繁打断）
- 帧在 PWM dv/dt 噪声下的抗干扰能力
