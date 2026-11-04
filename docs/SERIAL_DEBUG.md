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

## 5.5 RX 命令通道（L2）

固件在 `base_diag` 里轮询接收，**只用 `if (RI)`，不开 UART 中断**，因此不扰动
20 kHz 主环。只实现读，不实现写、暂停、断点。

### 请求（PC → 固件）

魔数 `0x3C 0xC5`。

```
READ_MEM（8 字节）:
  0  2  魔数 0x3C 0xC5
  2  1  命令 0x01
  3  1  长度 N（1..64）
  4  3  地址，大端 A23..A0
       最高字节同时是空间选择：0x00=DATA, 0x01=EDATA, 0x02=XDATA
  7  1  CRC-8（poly 0x07, seed 0）覆盖字节 0..6

PING（5 字节）:
  0  2  魔数 0x3C 0xC5
  2  1  命令 0x02
  3  1  保留 0
  4  1  CRC-8 覆盖字节 0..3
```

**注意 `READ_MEM` 是 8 字节**（魔数2+命令1+长度1+地址3+CRC1）。早期文档误写为
7 字节，因为把「3 字节地址」错数成「2 字节地址 + 空间选择」两个字段；实际上
空间选择就是地址最高字节，不额外占位。`tools/dbg/protocol.py` 的输出是权威：

```
build_read_mem(0x01, 0x1E5, 4) -> 3c c5 01 04 01 01 e5 0b
```

### 响应（固件 → PC）

魔数 `0x5C 0xC5`。**必须与 L1 诊断帧的 `0xA5 0xC3` 不同**：解析器先按魔数
同步、再把 `byte[4]` 当数据长度，所以一个 33 字节的 L1 帧若 `byte[4] <= 64`，
解析器会等那么多字节、把紧跟其后的真实响应吃掉。实测表现为偶发
`no response`，而链路本身是好的。

```
  0   2  魔数 0x5C 0xC5
  2   1  命令回显
  3   1  状态（0=OK, 1=地址越界, 2=命令未知, 3=参数错）
  4   1  数据长度 N
  5   N  数据
 5+N  1  CRC-8 覆盖字节 0..4+N
```

### 地址空间边界

| 空间 | 选择字节 | 合法地址 |
|---|---|---|
| DATA | `0x00` | `0..0x7F` |
| EDATA | `0x01` | `0..0x7FF` |
| XDATA | `0x02` | `0..0xFFFF` |

越界返回状态 1，**绝不读越界**。

### 时序预算

最长响应 `5+64+1 = 70` 字节，在 232558 Bd 下约 **3.0 ms** 前台阻塞。
这是可接受的上限，也是不要在中断里发送的又一个理由。

### 用法

`--map` 默认指向 `firmware/DirectApp/Listings/BenchRun/AI8051U_BenchRun.map`
（与 `base_diag` 对应的那份），通常不用写。

```fish
# 列符号
python3 tools/dbg/read_mem.py --list

# 找符号地址
python3 tools/dbg/read_mem.py --find zero_crosses

# 检查链路
python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 --ping

# 监视单个变量
python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 --watch zero_crosses

# 一次监视多个变量（逗号分隔，同一行输出，采样几乎同时）
python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 \
    --watch zero_crosses,average_interval,commutation_interval
```

### 多字节变量是大端

Keil C251 是**大端**目标，`uint16_t` 高字节在前。主机必须按大端解码。

这条踩过一次：`decode_value()` 曾按小端解，结果不是崩溃而是**给出看似合理的错数**——
`zero_crosses` 读成 3328/3072/10240（真值 13/12/40），`average_interval` 读成约
15000 µs（换算 90 rpm），而电机实际在高速转。错误数据把排查方向带到了"解析器丢字节"
上，浪费了一轮分析。

识别特征：**固件自身算术自相矛盾**时就该怀疑解码。`commutation_interval` 15.9 ms
意味着 90 rpm，但同一份数据里 `zero_crosses` 在快速增长，两者不可能同时成立。

### 抓数据时用 `base_rx`，不要用 `base_diag`

`base_diag` 每 0.5 s 还会发一个 33 字节的 L1 帧（约 1.4 ms），和请求/响应抢同一条线。
`base_rx` 是同一个镜像但**关掉了周期帧**（`DIRECT_APP_BENCH_DIAG_NO_FRAMES=1`），
链路完全交给 RX 通道。

运行中**不需要管上电顺序**：脚本一直采样，目标没应答就把这一轮丢掉、继续下一轮。
上电前后都在采，上电瞬间自然被捕获。

```fish
# 先烧录
python3 tools/flash/stcgal_flash.py --image base_rx --run

# 再启动采样（会一直跑，随时给板上电/断电）
python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 \
    --duration 30 --csv /tmp/startup.csv \
    --watch zero_crosses,average_interval,commutation_interval
```

参数说明：

| 参数 | 作用 |
|---|---|
| `--duration N` | 采满 N 秒自动停，不用手动 Ctrl-C |
| `--interval S` | 采样间隔，**默认 0 = 尽可能快**（约 600 Hz） |
| `--csv PATH` | 同时写 CSV，便于事后画图 |

**没有「等待上电」这个门控**，这是有意的。早期版本用 PING 轮询等目标上线，实测不可用：
上电瞬间适配器可能从 USB 掉线、引脚电平未定义、板子复位后又马上打印横幅，
等待的那个字节混杂在噪声里，要么超时要么把解析器状态弄坏。

现在的做法是每轮先清空接收缓冲，再发请求；没应答就只累计 miss、**每秒最多打印一行**
`... waiting for the target (N miss(es))`，采到就正常打印一行并在行尾标
`<- target answered` —— 这个标记就是板子起来的时刻。

默认间隔为 0 是有意的：一次往返 26 字节 = 1.12 ms，理论可达 ~890 Hz；限制它的
应该是链路，而不是脚本里的 `sleep`。需要降低频率时显式给 `--interval`。

### 抓住瞬时事件：`--start-when` 与 `--buffer`

默认行为是「第一条成功采样才开始计时」，这在追瞬时事件时会**漏掉事件本身**：
实测首次样本出现在脚本启动后 **4.1 秒**，力矩突变就在这段盲区里。

`--start-when` 让采样从第一次应答就开始，只在表达式首次为真时**才开始记录**，
`--buffer` 保留事件前 N 秒的环形缓冲：

```fish
python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 \
    --start-when 'zero_crosses>100' --buffer 3 --duration 10 \
    --csv /tmp/event.csv \
    --watch running,filter_level,zero_crosses,average_interval,commutation_interval
```

- 表达式对**当前采样值**求值，所以条件在跨越那一刻的样本上就触发
- 触发时先回放环形缓冲（只写 CSV，不刷屏，避免把后续实时样本挤掉），
  再继续实时记录，事件前后连续
- `--duration` 只计**已记录**的样本，等待目标的时间不计
- **CSV 每行都 fsync**：运行结束时通常是给板子断电，只 `flush()` 会留在页缓存里丢失
- 记录期响应超时放宽到 150 ms：故障期间固件错过换相截止、主循环被占满，
  串口轮询跟着变慢，用 12 ms 会让最需要的数据全部超时

### 采样间隔

`flush_input()` 每轮调用会触发 Linux 的 `tcdrain` 往返，实测把中位间隔拖到
**10.5 ms**（链路理论值约 1.5 ms）。现在只在链路刚建立或出错后才 flush，
`RESPONSE_TIMEOUT_S` 也从 50 ms 收到 12 ms。

### 多变量读取会自动合并

`--watch` 不是每个变量发一次请求，而是先按地址排序、把相邻的合并成一次
`READ_MEM`。上面那三个变量在 EDATA 里是 `0x01E5 / 0x01EB / 0x01EF`，
所以合成**一次 12 字节读**而不是三次往返。

这不只是省时间：三个值来自同一次采样，`commutation_interval` 与
`average_interval` 的对比才有意义（分三次读的话，电机在两次读之间已经转过几圈了）。
合并时受 `BENCH_RX_MAX_LEN = 64` 约束，超出的会拆成多次。

默认每次读 2 字节（`--width` 可改）。`.map` 只带段名和地址、不带 C 类型，
所以宽度只能猜；对本台架关心的计数器/间隔/占空比，2 字节是对的。

符号表在 PC 端解析，固件只提供通用「读内存」。这样 watch 任意变量固件零成本，
且符号随编译自动更新，不会像手写地址表那样漂移。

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
