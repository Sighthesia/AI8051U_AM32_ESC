# 台架实验固件变体

由 `tools/build_variants.py` 生成，全部 `0 Error(s)`。
本节数字与 `manifest.json` 由脚本在每次构建结束时自动重算，不要手改
（2026-11 之前这两个文件是手工维护的，因此一度与其描述的 hex 差了 +11 字节 code 并引用了错误的 sha256）。

## 镜像身份表

烧录前先看这张表确认 sha。`stcgal_flash.py` 现在每次都会打印 sha256 和 code
大小，并与 `manifest.json` 交叉校验——不一致直接拒绝烧录。

| 镜像 | code | sha256（前16） | 状态 |
|---|---|---|---|
| `base` | 15451 | `30c058d28ea6c711` | **文档记录的可靠版本**，`c2e73b7`..`fa1391e` 期间未变 |
| `base_diag` | 16733 | `58b052425e3cf77e` | 二进制串口诊断，`tools/dbg/decode_frames.py` |

### 为什么单独列这张表

2026-11 期间 `base/` 目录的内容被反复重建，而烧录工具只报告路径、不报告
sha，于是连续几轮实际烧的是「我改过的版本」而不是「文档记录的那版」，
用户看到的症状（开环起转、闭环刮擦）与文档描述不符，排查方向被带偏了两次。

根因是**目录名 ≠ 内容**：`build_variants.py` 会把不同 Define 的变体依次编到
同一个 `Objects/BenchRun`，再把产物拷进各自的目录；只要有人重编，
`base/` 的内容就变了，而名字不变。

现在的防护：
- `stcgal_flash.py` 打印 sha256 + code 大小，并与 manifest 比对
- `verify_direct_app.py` 的 `C-07` 校验 manifest 与磁盘 hex 一致
- 本表记录「哪个 sha 对应哪个行为状态」

## 当前镜像（2 个）

| 变体 | 内容 | code | sha256(前16) |
|---|---|---|---|
| `base` | 10 % 油门（对照组，正常转动） | 15462 | `115ad289eb4e914b` |
| `base_diag` | 同一 10 % 油门；115200 8N1 TX-only 状态诊断 | 16668 | `52f38098dbcf8660` |

两个镜像都带 `DIRECT_APP_BENCH_RUN=1` + ACK + B2..B5 全 `=1`，
**会真正驱动电桥**：只能无桨、限流电源上测。

参数：

| 变体 | THROTTLE | 说明 |
|---|---|---|
| `base` | 247（默认） | 10 % 占空比，15° 提前角 |
| `base_diag` | 247（默认） | 同上 + P3.1 每秒一行状态，不改变保护配置 |

> 2026-11 之前本目录有 7 个镜像，另 5 个（`hs45*` / `hs90brake`）属于
> 2026-10-21 的高速与刹车调查，结论已全部写入 `BENCHRUN.md` §7.16–7.19。
> 它们已退役：定义仍在 `tools/build_variants.py`，需要对比时显式重建
> （`python3 tools/build_variants.py hs45coast`）。

## 已退役的变体

## 唯一可用基线：`ss15hold` = `9a8aa233`

**2026-11-04 用户实机确认：这个镜像换 1700KV 电机后上电直接全速。**
它是目前唯一有实机证据的正常工作镜像，任何改动都以它为对照。

| 项 | 值 |
|---|---|
| 变体名 | `ss15hold` |
| sha256（前16） | **`9a8aa233ba8118c3`** |
| code | **15393** |
| 配置 | 14.9 % 占空比 + 软启动 298 |
| 来源 | `5696f4f` 的构建产物，`58628a5` 从 git 历史取出，**未经重编** |

### 为什么它不能重新构建

当前源码构建同一个变体会得到 `f2b0ec83` / code 15876，**比它大 483 字节**。
差异是 `5696f4f` 之后的修改，其中 `filter_level` 从 `2` 改成 `10`
（`1ec4da0`）直接作用于过零判定，会改变运转行为。实机验证表明
`f2b0ec83` 上电有串口输出且到不了全速，**所以不能拿它替代基线**。

结论：**这个基线只能从 git 取，不能构建。**

### 两条会破坏它的路径（都踩过）

1. `build_variants.py` 默认会 `prune_retired()`，把 `ss15hold/` 整个删掉
2. `python3 tools/build_variants.py ss15hold` 会把它覆盖成当前源码的构建结果

两者都能用 `git checkout -- firmware/DirectApp/bench-variants/` 恢复，
但烧录前必须先确认 sha：

```fish
sha256sum firmware/DirectApp/bench-variants/ss15hold/*.hex
# 必须是 9a8aa233ba8118c3
```

### 重构期间的规矩

拿 `ss15hold` 做对照时，**不要构建它**。改完代码构建出的新镜像
与 `f2b0ec83` 比较没有意义（基线不同），必须与 `9a8aa233` 的实机行为比较。

### 2026-11-05：让当前源码重新达到全速的尝试失败了，到此为止

`9a8aa233` 是 `5696f4f`（10-21）的产物。当前 HEAD 比它多 57 个提交，
构建同一个变体得到 `dc3e71ac` / code 15666，**转速明显低于全速**。

为了找出是哪儿丢了速度，做了七次「改一处、烧一次」的实验，全部无效：

| # | 假设 | 改动 | 结果 |
|---|---|---|---|
| 1 | `directAppBenchTick` 399 字节超预算 | 压到 265 | 仍低速 |
| 2 | `directAppBenchInit` 里 1.6 s 状态闪灯 | 移除 | 仍低速 |
| 3 | `filter_level` 2→10 过度滤波 | 变体 `ss15fl2` 改回 2 | 仍低速 |
| 4 | `benchInit` 与 `5696f4f` 不等价 | 逐行对齐 | 仍低速 |
| 5 | IAP 地址模型（区内偏移）导致设置写入失败 | 切回绝对地址 | 仍低速 |
| 6 | nFAULT 消抖 + EEPROM 失败闪灯进热路径 | 都改成仅 DIAG | 仍低速 |
| 7 | 上述全部加上 | code 15666 | 仍低速 |

**结论：原因未知，不再猜。** 七个假设都被证伪，说明问题不在
`directAppBenchTick`/`benchInit`/`filter_level`/IAP 地址这几条路径上。
继续盲改只会浪费烧录次数。

对照数据（都实测过）：

| 镜像 | code | 实测 |
|---|---|---|
| `9a8aa233`（`5696f4f`） | 15393 | ✅ 全速 |
| `817650e9`（`739742b`，`ss15pre`） | 15580 | ✅ 全速 |
| `dc3e71ac`（当前源码 + 上述 1/2/6） | 15666 | ❌ 低速 |

`739742b` 能全速而当前不能，说明丢失发生在 `739742b..HEAD` 之间，
但**不是**上面那七项。若将来重开这个调查，**先测量再改**：
烧 `ss15crx`（带串口读内存），读 `duty_cycle` / `commutation_interval` /
`startup_max_duty_cycle` 的实际值，判断是占空比被限还是换相变慢。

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
| `hs45noguard` `hs45hold` `hs45coast` `hs45brake` `hs90brake` | 2026-10-21 高速/刹车调查已完成（BENCHRUN.md §7.16–7.19）；抖动已归因硬件，无需再保留 5 份 50 kB 近似镜像 |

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
python3 tools/build_variants.py                 # 只编译上面 2 个活跃变体
python3 tools/build_variants.py base base_diag  # 指定变体
python3 tools/build_variants.py hs45coast       # 复现已退役变体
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
