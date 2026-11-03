# 台架实验固件变体

由 `tools/build_variants.py` 生成，全部 `0 Error(s)`。
本节数字与 `manifest.json` 由脚本在每次构建结束时自动重算，不要手改
（2026-11 之前这两个文件是手工维护的，因此一度与其描述的 hex 差了 +11 字节 code 并引用了错误的 sha256）。

## 当前镜像（7 个）

| 变体 | 内容 | code | sha256(前16) |
|---|---|---|---|
| `base` | 10 % 油门（对照组，正常转动） | 15462 | `115ad289eb4e914b` |
| `base_diag` | 同一 10 % 油门；115200 8N1 TX-only 状态诊断 | 16668 | `52f38098dbcf8660` |
| `hs45noguard` | 45 % → 10 % → 滑行，**无守卫** | 15920 | `5afff646e17ed9f0` |
| `hs45hold` | 45 % → 45 % → 滑行，无守卫 | 15913 | `e172da76710fa500` |
| `hs45coast` | 45 % → 10 % → 滑行，守卫 20 µs | 15967 | `ef4a49bfe186304b` |
| `hs45brake` | 45 % → 10 % → 75 % 刹车，守卫 20 µs | 16037 | `40f07af945a1c9e2` |
| `hs90brake` | 90 % → 10 % → 75 % 刹车，**无守卫** | 15990 | `8f94e014949741d2` |

七个镜像 SHA256 全部唯一。参数逐个核对 `build.txt`：

| 变体 | THROTTLE | HIGH | LOW | BRAKE | 周期数 | 守卫 |
|---|---|---|---|---|---|---|
| `base` / `base_diag` | 247（默认） | — | — | — | — | 无 |
| `hs45noguard` | 930 | 900 | 200 | 0 | 3 | 关 |
| `hs45hold` | 930 | 900 | **900** | 0 | 3 | 关 |
| `hs45coast` | 930 | 900 | 200 | 0 | 3 | 20 µs |
| `hs45brake` | 930 | 900 | 200 | 1500 | 3 | 20 µs |
| `hs90brake` | 1844 | 1800 | 200 | 1500 | **2** | 关 |

> **已作废的旧结论**：本文曾写「`hs45brake` 与 `hs90brake` 的 code 相同（16026）」。
> 当前两者为 16037 / 15990，不同。当时相同是因为两者编译于同一版源码且
> 参数不改变 code 段长度；重编后 code 已分别变化，不要再用 code 相等来推断参数相同。
> 参数一律以 `build.txt` 为准。
> 同理，旧表把 `hs90brake` 记为「守卫 12 µs」，实际 `BENCH_MAX_SPEED_INTERVAL_US=0`（守卫关闭）。

## 已退役的变体

以下变体**不再默认编译**，镜像也已从本目录删除（它们由旧源码构建，
留着容易误烧并张冠李戴）。定义仍保留在 `tools/build_variants.py` 里，
需要复现时显式指定名字即可：`python3 tools/build_variants.py adv0`

| 变体 | 退役原因 |
|---|---|
| `adv0` `adv1` `adv3` | 提前角 4 个值全部实测无效果（BENCHRUN.md §7.10） |
| `thr15` `thr20` | 20 % 区间已知触发 nFAULT，改由 profile 模式覆盖 |
| `d225`–`d375` | 10–20 % 细扫，已被 profile 取代。`d275` 曾在本目录残留一份镜像（与 `Objects/BenchRun` 逐字节相同），2026-11 已删除 |
| `ss10hold` `ss15hold` `ss20` `ss20s10` | 软启动自检已完成，起转/运行分离已并入 profile |
| `sweep` `sweepfast` | 粗扫被 profile 取代 |

## `base_diag` 状态行

`base_diag` 保持 `base` 的油门和保护配置，仅启用低频 UART 状态报告。TX 为 P3.1/U4.4，
接 USB-TTL RX；U4.2 接地；PC 端设 115200 8N1。不得连接适配器 TX 或 U4 的 5V。
事件计数在中断中只递增，完整状态行由前台循环输出，约每秒一行：

```text
BENCHDIAG base10 115200 8N1 TX=P3.1
stage=periph enable=1 nfault=1
stage=eeprom_read
stage=eeprom_ready
stage=pre_gate
stage=driver_wake
stage=tune_done
stage=bench_init_done
state ready=1 started=1 stopped=0 armed=1 running=0 old=1 step=1 nfault=1 zc=0 ci=12500 wt=0 sp=141 dc=0 start=0 com=0 cmp=0 t0=0 stop=0 nh=0 nl=0 eno=3F ccer1=00 ccer2=00 bkr=88
```

`stop` 值：`0` 无停止、`1` nFAULT、`2` 超速保护、`3` profile 完成、`4` sweep 完成。
`start/com/cmp/t0` 分别是 `startMotor()`、`commutate()`、比较器 ISR 和 Timer0 回调的累计次数。
`nh` 是 20 kHz 采样中 nFAULT 被拉低的累计次数，`nl` 是最长连续拉低长度（单位 tick，50 µs）。
`nfault` 字段打印的是反相值：`1` 表示 nFAULT 引脚为高（无故障），`0` 表示正在拉低。

该镜像把 nFAULT 停止条件做了 1 ms 消抖（`BENCH_DIAG_NFAULT_CONFIRM_TICKS=20`）：
`directAppFaultPinAsserted()` 每次调用都会重配引脚，单个 20 kHz 采样不足以证明真实故障。
`base` 及其它变体仍是单次采样即停，HEX 与本改动前逐位一致。

## `filter_level = 0`：已实测的负结果，不要再挖

参考工程 `interruptRoutine()` 的确认循环是 `for (i = 0; i < filter_level; i++)`，
而 `filter_level` 固定为 0，因此这个循环一次也不执行：PWM dv/dt 之后的第一个比较器
边沿就被直接接受，前面只有 CMPCR2 的 1.075 µs 硬件数字滤波。AM32 2.21 对同一变量
是自适应的（3 / 6 / `map(average_interval,100,500,3,12)`），`bench_run.c` 的高速段
注释也写着「filter_level is only 3」。

该值已做成 Keil 可覆盖的 `DIRECT_APP_BENCH_FILTER_LEVEL`（默认 0，所以 `base` 与
`base_diag` 的 HEX 逐位未变）。2026-10-30 用 `=3` 的临时变体在会抖动的板子上实测：
**`ci` 抖动与 `zc` 归零频率均无改善**；随后更换 PCB，抖动消失。结论是那次的抖动来自
该块板子的硬件，不是过零确认深度。`=3`/`=5` 的变体已删除，勿再重复该实验。

`filter_level = 0` 本身仍是事实，但它是「参考固件缺少 AM32 的自适应滤波」，属于固件
成熟度问题，与本次抖动无关。要把参考镜像做稳，应移植 AM32 的自适应取值，而不是
写死一个常数。

## 编译

```fish
cd firmware/DirectApp
python3 tools/build_variants.py                 # 只编译上面 7 个活跃变体
python3 tools/build_variants.py base hs45coast  # 指定变体
python3 tools/build_variants.py adv0            # 复现已退役变体
```

不带参数时会**自动删除**已退役变体的目录，避免旧镜像堆积；
构建结束（含失败）后都会重算 `manifest.json`。
脚本会临时修改 `.uvproj` 的 Define，结束或失败时自动还原。

## 烧写后先确认的事

| 现象 | 含义 |
|---|---|
| 上电后灯按位闪 1/2/3/4/5 下 | 上次复位原因（外部/取指/软件/看门狗/低压） |
| **慢闪 5 次后熄灭** | 驱动拒绝使能（nFAULT 唤醒时即低） |
| 三声上电音 + 解锁音 + 起转 | 正常 |

详细灯码见 `BENCHRUN.md` §7.14 / §7.15。

## 历史实测结论（镜像已删，结论保留）

| 占空比 | 结果 |
|---|---|
| 10 % | 起转后约 1.8 s 抖动，之后自行恢复 |
| 11.2 – 15 % | 一次连续转动 |
| 20 % | 大概率直接堵转，nFAULT 被拉低 |

**非单调**：不是"越大越好"。提前角 4 个取值全部实测无效果。
