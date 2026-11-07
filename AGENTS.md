# AI8051U / STC32 直启 AM32 电调（Keil C251）

AM32 2.18 裁剪定制版，reset vector = `0xFF0000`、无 bootloader。

## 当前状态（2026-11-05，先读这节）

**固件源码已回退到 `5696f4f`，当前源码可以重新构建出全速镜像。**

### 这是怎么发生的

2026-11-05 为了找回速度做了七次假设驱动的实验，全部失败。最后放弃
「在 60 个提交之上修复」，改为**把固件源码整体回退到 `5696f4f`**
（`git checkout 5696f4f -- firmware/Src firmware/Mcu firmware/Inc
firmware/DirectApp/AI8051U_DirectApp.uvproj`）。

回退后 `build_variants.py ss15hold` 直接得到 **`9a8aa233` / code 15393**，
逐字节一致。**构建可复现性因此得到证明：同一份源码 → 同一个 sha。**

| 项 | 值 |
|---|---|
| 源码状态 | `5696f4f`（2026-10-21） |
| 构建结果 | `ss15hold` = **`9a8aa233ba8118c3`**，code 15393 |
| 实测 | 2026-11-04 换 1700KV 电机后上电直接全速；复烧确认 |

### 回退丢掉了什么

`firmware/Src`、`firmware/Mcu`、`firmware/Inc` 恢复到 `5696f4f`，
**60 个提交里的固件改动全部丢失**：

| 丢失的功能 | 影响 |
|---|---|
| **串口诊断（L1 帧 + L2 读内存）** | `tools/dbg/read_mem.py`、`decode_frames.py` 对当前固件无效 |
| EEPROM v4 双视图 | 回到 v2 单视图，`iap_set_address()` 用绝对地址 |
| nFAULT 1 ms 消抖 + 引脚重配修复 | 不存在（`5696f4f` 本来就无此问题）|
| 2.21 契约文件 `am32_221_contract.c` | 文件仍在磁盘但不在 `uvproj` 里，不参与构建 |
| `DIRECT_APP_CMPCR2_LCDTY`、`CMPO_ON_P41` 等变体宏 | 不存在，相关变体会退化成普通构建 |

**保留的**：`tools/`、`docs/`、`AGENTS.md`、`build_variants.py`、
`verify_direct_app.py`（都在回退范围之外）。

### 静态检查的变化

`verify_direct_app.py` 从 237 checks / 4 warning 变为
**185 checks / 7 warning / 0 failure**。少掉的检查针对的是已随回退
移除的功能，现在以 `None`（WARN）报告而不是 FAIL，这样「功能不存在」
保持可见，同时不掩盖真正适用的检查。7 条 warning 里包括：

- `S-01` 固件没有诊断通道
- `AC-04` 没有 EEPROM 范围预检
- `AC-11` 没有 arming tone 宏
- `AC-04` IAP 用绝对地址（这是本源码状态的既定行为）

**负向验证过**：往 `direct_app.c` 注入 `CMPOE = 1` 后 B1 检查 FAIL，
还原后 PASS——这些放宽的检查仍然能抓住真问题。

### 2026-11-05 的恢复决定：不恢复诊断通道

试过 `git show 739742b -- firmware/Src/bench_run.c | git apply`，失败：
`739742b` 的诊断代码建立在它之前 16 个提交之上（`benchStopMotor`、
`benchDelayMs`、`bench_ready` 门控等），`5696f4f` 里没有这些，7 个 hunk
有 5 个打不上。

**决定：不恢复诊断通道。** `5696f4f` 本来就没有它，调试继续用 LED 闪码。
`tools/dbg/read_mem.py` 与 `decode_frames.py` 对当前固件无效，不要照文档用。

若将来确实需要，**在 `5696f4f` 之上新写一个极简版**（只做「按地址读内存」，
不做 L1 状态帧、不在 ISR 里发送），不要整体取回 `739742b`——那会把 144 字节的
热路径开销和随之而来的低速一起带回来。

### 安全链在 `5696f4f` 上是完整的

回退后专门核对过，不需要额外恢复：

| 项 | 状态 |
|---|---|
| `DIRECT_APP_MOTOR_ENABLE_ACK` 默认值 | `0`（电机默认不放行）|
| `directAppSafeOutputs()` 顺序 | `ENO=0` → `CCER1/CCER2=0` → `BKR=0`，**顺序正确** |
| `bench_run.c` 调用 `directAppFaultPinAsserted()` | **0 次**（没有每秒 20000 次写 SFR 的问题）|

`68918cd`（CCER-before-CEN 保护）和 `3ba4808`（nFAULT 引脚重配）都不需要
摘过来：前者在 `5696f4f` 里代码顺序本来就对（那条提交主要是文档和静态检查），
后者针对的问题在 `5696f4f` 里不存在。

### 2.21 接入的当前分工（2026-11-07）

`am32-221-upgrade` 分支上，2.21 的 `main.c` 已适配并链接进固件，但**八个核心换相函数
仍来自原版 `commutate.c`**：

| 部分 | 来源 |
|---|---|
| `main()`、`tenKhzRoutine()`、`getSmoothedCurrent()` | 2.21 `main.c` |
| `commutate`/`interruptRoutine`/`PeriodElapsedCallback`/`zcfoundroutine`/`getBemfState`/`advanceincrement`/`startMotor`/`changeCompInput` | 原版 `commutate.c` |

**八个核心函数必须整体切换，不能只切一个。** 试过只把 `commutate()` 换成 2.21 版本：
转速低、电流 1.1 A → 4 A、力矩抖动。原因是两套 `step` 约定（2.21 用 1..6、
原版用 0..5），同一个 `step` 值差一个相，换相时刻整体偏移一相。

用 `.map` 文件可以一眼看出谁是谁：`?PR?COMMUTATE?_?MAIN` 是 2.21，
`?_?COMMUTATE` 是原版。

**2.21 已全部接入（2026-11-07）：八个核心函数 + `main()` + `tenKhzRoutine` 都来自
2.21，台架实测正常转速、正常电流。**

| 镜像 | code | 内容 | 实测 |
|---|---|---|---|
| `e7177caf` | 15685 | 八个函数原版 | 正常 |
| `32fd11ed` | 15700 | + `SET_TEMP_COMP_PWM` 宏 | 与上者一致 |
| **`b0556a3f`** | **15647** | **八个函数全 2.21** | **正常转速、正常电流** |

接入时踩到三个坑，前两个形状相同——**2.21 新增的全局变量，唯一赋值点在它自己的
`loadEEpromSettings()` 里，而那个函数被本工程的 `eeprom.c` 版本替代**：

| 变量 | 不补的后果 |
|---|---|
| `temp_advance` | 停在 2（2.18 单位），提前角 1.875° 而非 15° |
| `polling_mode_changeover` | 停在 0，`ci < 0` 永不成立，电机永留轮询模式 → 低速 |

第三个不是全局变量：**`rising = step % 2` 两版文字相同但含义相反**（2.21 的 step
是 1..6、原版是 0..5），同一个相函数得到相反的极性，六相全反 → 过零在错误边沿
触发 → 4 A、剧烈抖动。修法是 `(step - 1) % 2`。

**排查这类问题的经验：切到 2.21 后发现某功能不工作，先 grep 该功能依赖的全局变量，
看它的赋值点是否在 `#if 0` 屏蔽的 `loadEEpromSettings()` 里。**

相函数读 `temp_comp_pwm` 会掉速，所以必须读 `eepromBuffer.eeppack.comp_pwm`。
2.21 的运行时覆盖（coast/brake on zero throttle、back-EMF timeout）通过
`SET_TEMP_COMP_PWM(v)` 宏同步到设置，见 `peripherals.h`。`C-09` 守着这条规则。

### `mcu_symbol_audit.py` 报 GAPS 是预期状态，不要去"修"

`python3 tools/mcu_symbol_audit.py --check` 在 `5696f4f` 上会报：

```
MISSING (2): enableCorePeripherals, initAfterJump
SHAPE (1):   comStep: main.c expects a function, Mcu exports fnptr_array
```

这三项是**接 AM32 2.21 才需要**的契约形状，不是当前代码的缺陷。
`enableCorePeripherals` / `initAfterJump` 由 `am32_221_contract.c` 提供，
而该文件回退后不在 `uvproj` 里，不参与构建。

**不要为了让这个审计通过而给 `comStep` 加函数包装。** 试过一次：
包装让 code 从 15393 变成 15416，镜像不再是已验证的那个，需要重新台架
验证转速——用「未验证的镜像」换「将来可能用得到的审计通过」不划算，
已撤销。

### 要接 AM32 2.21：开分支，不要动 `main`

`docs/AM32_221_UPGRADE_ASSESSMENT.md` §5 列了唯一有价值的路径，五步：

1. 整个接入 2.21 的 `upstream/Src/main.c`
2. 把 `commutate.c` 的八个核心函数移出
3. `Mcu/8051u/` 只留纯硬件层
4. 把 29 处 `directApp*` 安全逻辑改造成钩子
5. **重新验证整个安全链**（无法省略，必须台架）

第 4、5 步是「重做工程」级别的工作，且 §2 的逐函数对比结论是
**2.21 没有一处是本平台需要的算法改进**。

接它还需要 EEPROM v4 双视图（`df1af21`），而那正是回退时丢掉的改动之一。

所以：`main` 分支保持 `5696f4f` 不动，基线永远可用。要接就

```fish
git switch -c am32-221-upgrade 5696f4f
```

在分支上做完五步、每步台架验证，走通了再谈合并。

### 想恢复其它功能怎么办

**不要**直接 `git checkout <后来的sha> -- firmware/` 把整棵树换回来，
那会把速度问题一起带回来。正确做法是：

1. 从 `5696f4f` 出发
2. 一次只取一个提交的固件改动：`git show <sha> -- firmware/Src/... | git apply`
3. 每次构建并**实机验证转速**
4. 一旦变慢，就回退这一步并记录

注意：**后一个提交可能依赖前一个**（`739742b` 就是例子），所以顺序不能跳。
60 个提交里只有约 35 个动过固件，且多数是 bench 变体功能（profile、sweep、
高速实验），不是必需品。**先测量再改**，见「排查方法论」。

### 加速抖动：判断为可接受，但需实测确认

换 1700KV 电机后主要问题消失，唯一遗留是加速时抖动较大。判据：

| 抖动时电流 | 判定 |
|---|---|
| 小幅波动、转速稳定 | 正常加速瞬态，可接受 |
| **突增到 3–5 A 且转速不稳** | **失步**，不能上机 |

### 上机前必须做的事

`BENCHRUN.md:156` 明确记录台架固件**没有**堵转保护
（`stuck_rotor_protection=0`），唯一保护是限流电源。
`ss15hold` 的 defines 是 `DIRECT_APP_MOTOR_ENABLE_ACK=1` + B2–B5 全开，
**会真正驱动电桥**，只能无桨台架测试。

上机需要换 `DirectApp` 镜像、重开 B2–B5 并验证过流/堵转/低压保护实际生效。

## 相函数读独立变量会掉速（2026-11-06，机理未查明）

### 最重要的一条：单次观测不是结论

这一节曾经写成「EDATA 布局会改变转速」，依据是 `expC` 测到低速。
**复测 `expC` 得到全速**，那个结论当场垮掉。

那次误判的形状值得记住：四个镜像 code 全是 15393 字节，我找到的唯一差异是
两个 EDATA 变量的地址，就把相关性当成了因果，**每个镜像还只测了一次**。
`expC` 和 `expD` 之间只差 2 字节，且都在 **EDATA 初值表**里（启动时把 0 写到
某个地址），从机理上就不可能改变稳态转速——这一点当时已经该看出来。

**规则：任何「某变量/某地址导致低速」的判断，至少复测一次再写进文档。**
低速是可复现的现象还是别的因素，一次烧录分不出来。

### 目前确实成立的（多次验证）

| 事实 | 证据 |
|---|---|
| `ss15hold` = `9a8aa233` 全速 | 2026-11-04 起多次复烧 |
| `ss15hold221` 现为 `150e335c` 全速 | 与 `bis1` 逐字节相同 |
| 代码大小相同不代表行为相同 | 见下 |

### 已定位：相函数不得读 `temp_comp_pwm`

二分到单个文件：`ss15hold221` 的九个相函数读 `temp_comp_pwm` 时**转速减半**
（测了两次），只把这九处改回读 `eepromBuffer.eeppack.comp_pwm` 就**全速**。
其余改动（契约文件、钩子、EEPROM union、`eeprom.c` 那行赋值）全部保留。

| 变体 | 相函数读 | sha | 转速 |
|---|---|---|---|
| `ss15hold221`（旧） | `temp_comp_pwm` | `9350d51b` | ❌ 低速，两次 |
| `bis1` | 直接读设置 | `150e335c` | ✅ 全速 |
| `ss15hold221`（现） | 直接读设置 | `150e335c` | 与 bis1 逐字节相同 |

两个镜像只差 9 个字节（每相 1 个立即数），**指令序列相同、`.lst` 周期计数
也相同**，去掉 `volatile` 后 hex 逐字节不变。所以这不是限定符问题，也不是
读汇编能发现的问题。

**确定的是规则，不是机理：相函数里读独立变量慢，读设置字段正常。**
机理未查明，不再追查——它不改变该怎么做。

**这对接 2.21 是硬约束**：2.21 的 `phaseouts.c` 九处全写 `if (!temp_comp_pwm)`。
接入前必须先把它改成宏或改读设置，见 `docs/AM32_221_HOOK_DESIGN.md` §6.1。

### 代码大小相同、行为不同：这是真的

`ss15hold221` 与 `ss15hold` 的 `directAppBenchTick` 都是 `0xD7` = 215 字节，
`main()` 都是 2045 字节且地址完全相同（`FF00AE`–`FF08AA`）。

### 已排除的假设（都有数据，但注意这些都只有一个对照组）

| 假设 | 证据 |
|---|---|
| 代码变大拖慢 | 四个实验版本 code 全为 15393 |
| 热路径膨胀 | `directAppBenchTick` = 215 字节，与 `5696f4f` 相同 |
| `volatile` 读 EDATA 的开销 | 反汇编 `.lst` 里 `if` 判断周期数与直接读设置一致 |
| 相函数变慢 | 改回直接读只省 1 字节/相，code 总量不变 |
| EEPROM 版本判断 | `EEPROM_VERSION` 仍是 2，未改 |
| defines 差异 | `stage_entry(298,298)` 两边完全相同 |
| EDATA 变量地址 | `expC` 复测全速，地址假设作废 |

**结论：`ss15hold221` 低速的原因仍然未知。**

### 构建时会记录 `?STACK`

`build_variants.py` 每次构建把 `edata_stack_start` 写进 `build.txt` 和
`manifest.json`。它**不是已证实的判据**，只是没有更好抓手时的一个对照数字。
不要把它当成因果。

### 第四个丢基线的教训：不要执行破坏性验证

今天两次因「验证保护机制有效」而真的覆盖了基线：

1. 用 `--force-archive` 构建 `ss15hold` 去验证契约文件的影响
2. 用 `--force-archive ss15hold` 去验证「显式命名可以覆盖」

**正确做法是检查代码路径，不要执行那个分支。** 恢复靠
`git checkout HEAD -- firmware/DirectApp/bench-variants/ss15hold/`，
然后重建 `manifest.json`（`ss15hold` 的 sha 会被一起改掉）。

## 排查方法论（2026-11-05 的教训，代价很高）

### 先测量，再改代码

本次为了找回速度做了七次「改一处、烧一次」的实验，**全部失败**。
每一次都基于一个看似合理的假设，每一次都消耗一次编译和一次烧录，
最后仍然不知道为什么慢。

**正确顺序是：先用串口读出实际数值，再决定改什么。**
`tools/dbg/read_mem.py` 可以监视任意全局变量，不需要改固件：

```fish
python3 tools/dbg/read_mem.py --port /dev/ttyUSB0 --duration 5 \
    --watch duty_cycle,commutation_interval,startup_max_duty_cycle,filter_level
```

`duty_cycle` 小 → 占空比被限；`commutation_interval` 大 → 换相变慢。
这两个判断能直接把搜索范围砍掉一半，而盲改猜不出来。

### 诊断代码会改变被测行为

台架诊断（串口帧、RX 读内存）本身就会拖慢固件：一次 18 字节响应经
`bench_diag_putc()` 阻塞发送 774 µs，而换相周期只有 159 µs，等于
**4.9 个换相周期**。带诊断时测到的速度不代表真实速度。

所以：**有诊断和没诊断的数据不能混用**，比较镜像时必须确认两边的
`DIRECT_APP_BENCH_DIAG` 状态一致。

### 归档镜像的地位

archive 里的 hex 是**字节**，不是**源码状态**。它可以复现该字节的实测行为，
但不代表“用当前源码能构建出等价物”。两者混淆过一次，导致
「文档说这版正常」被用来推断当前板子的行为，方向错了半天。

判断烧的是什么，**只看 sha256**，不看目录名、不看构建脚本的说明。

### 跨提交排查要靠二进制对比，不靠读代码

两次尝试派子代理做「读完 57 个提交找原因」，都超时或返回空。
真正有效的是：

1. 确认构建可复现（同一源码 → 同一 sha，连编两次比对）
2. 用 `git checkout <sha> -- <paths>` 切到嫌疑提交，构建，记录 code 和 sha
3. 用 C251 的 `.map` 文件做**函数级大小对比**，直接看出哪个函数变了

```fish
# map 里每个 CODE 段的大小
python3 -c "
for line in open('firmware/DirectApp/Listings/BenchRun/AI8051U_BenchRun.map'):
    p=line.split()
    if len(p)>=7 and p[0].endswith('H') and p[5]=='CODE':
        print(p[2], p[6])
"
```

### 构建可复现性先验证

怀疑「构建结果不可复现」之前，先确认：同一份源码连编两次是否得到同一 sha。
本次验证过一次：`5696f4f` 的源码构建出**正是** `9a8aa233`，逐字节一致。
这排除了工具链漂移，把问题锁定在源码差异上。

`build_variants.py` 会在每次构建前清空 `Objects/BenchRun`——UV4 是增量编译，
切换 Define 不该复用上一个变体的 `.obj`，否则结果依赖构建顺序。

## 上机前检查清单

`docs/PRE_FLIGHT_CHECKLIST.md`。核心事实：**现在还不能上机。**

`ss15hold221` 是台架镜像，`bench_run.c` 在初始化时把堵转/失速/低压/刹车保护
全部关掉，唯一保护是限流电源。上机必须换镜像并逐项实测保护生效。

四个阻断项里 **B3（油门输入）最硬**：板上没有可用的油门脚
（`THROTTLE_PWM_INPUT_WIRED=0`），台架用固定油门绕过，上机绕不过去。
**B4（电流采样）未标定，不得声称过流保护可用。**

## 2.21 移植的记录

三份文档，各有分工：

| 文档 | 用途 |
|---|---|
| `docs/AM32_221_PROGRESS.md` | 进度总结：做了什么、阶段划分、回退路径 |
| `docs/AM32_221_PORTING_PITFALLS.md` | **移植坑记录，按「下次会不会再踩」排序** |
| `docs/STC_FORUM_QUESTION_EDATA_SPEED.md` | EDATA 读取掉速问题的论坛提问文案（可直接发） |

**最有用的一条排查经验**（写在 PITFALLS 第一节）：切到 2.21 后发现某功能不工作，
先 `grep` 它依赖的全局变量，看唯一赋值点是否在 `#if 0` 屏蔽的
`loadEEpromSettings()` 里。`temp_advance`、`polling_mode_changeover` 都是这个形状。

## 仓库结构
- `firmware/` — 固件源码（`Src/`、`Inc/`、`Mcu/8051u/`）。板级引脚/通道的**唯一入口**是 `firmware/Inc/targets.h`。
- `firmware/DirectApp/` — 唯一 Keil 工程 `AI8051U_DirectApp.uvproj`、板级文档、静态校验脚本、台架记录。
- `ref/` — 只读上游参考（761 MB：AM32、AM32-bootloader、Icey7122 移植、Seekfree 库、网表）。**禁止修改、暂存或提交**（`.gitignore` 已忽略）。
- `.specs/2026-10-18-ai8051u-am32-direct-app-migration.md` — 验收契约 AC-01..AC-11，动代码/文档前先对照。
- `.agents/skills/siglent-sds800xhd-control/` — 台架示波器（Siglent SDS824X HD，TCP 5025）操作技能。
- `firmware/AM32Core/upstream/` — AM32 **2.21 逐字节原版**（只读参照，不参与构建），由 `tools/am32_provenance.py --check` 校验。
- `docs/AM32_221_UPGRADE_ASSESSMENT.md` — **为什么本工程停在 2.18 而不升级 2.21** 的逐函数对比与结论。动 AM32 相关代码前先读。
- `docs/DIRECTAPP_PORT_LESSONS.md` — 姊妹工程 DirectAPP 的移植经验（栅极判定方法、延时回绕、闭环抖动 11 项排除记录、安全链设计教训）。
- `docs/DIRECTAPP_ADAPTER_ARCHITECTURE.md` — DirectAPP `AM32Port/` 适配层的结构记录（5294 行，10 个模块）。含可直接复用的契约：两个安全输出函数的分离、驱动使能握手、`CEN` 永不清除的不变式、六步角色表、P4.1 诊断通道互斥设计。**若将来要重做适配层，先读这份。**
- `docs/AM32_CHANGELOG.md` — AM32 来源、commit、许可证与本地硬件层边界。
- `docs/FLASHING.md` — stcgal 烧录手册（接线、三个必选参数、为什么不能用 STC-ISP 改 EEPROM 区）。
- `tools/flash/stcgal_flash.py` — 烧录入口，依赖已 vendored 在 `tools/flash/vendor/`，无需 pip/venv。
  **每次都会打印 sha256 与 code 大小并与 manifest 交叉校验**，不一致直接拒绝烧录。
  烧录前务必核对 sha，不要只看镜像名。
- `docs/SERIAL_DEBUG.md` — 串口调试协议与用法（二进制诊断帧 + RX 读内存命令）。
- `docs/SERIAL_DEBUG_RATIONALE.md` — **为什么**这么做：波特率取舍、PC 采样为何不可行、
  为什么"暂停"是危险操作。动串口调试前先读。
- `tools/dbg/decode_frames.py` — 解码 L1 二进制诊断帧（`--port` 或 `--file`）。
- `tools/dbg/read_mem.py` — L2 读内存工具：`--watch <变量名>` 实时监视任意变量，
  符号表由 `tools/dbg/mapfile.py` 从 `.map` 解析。**只读**，无写命令、无暂停命令。
- `tools/dbg/protocol.py` — RX 帧编解码 + CRC-8，与固件 `directAppBenchDiagRxPoll()` 对应。
- `tools/am32_provenance.py` — `--sync` 从 `ref/AM32` 复制到 `firmware/AM32Core/upstream/`，`--check` 用 `docs/AM32_MANIFEST.sha256` 白名单校验（当前 PASS，36 文件）。
- `tools/mcu_symbol_audit.py` — 比对 AM32 2.21 上游 `main.c` 期望的符号与 `Mcu/8051u/` 实际导出。**当前 `--check` 退出码 1**：唯一缺口是 `comStep` 形状不一致（`main.c` 要函数，`phaseouts.h` 给 fnptr_array）；接 2.21 前必须补 `void comStep(char)` 包装。

## 与姊妹工程的关系
`AI8051U_AM32_ESC_DirectAPP` 是同一硬件的另一条路线（AM32 2.21 原版 + 自研 `AM32Port/` 适配层）。
它**能起转但闭环换相抖动未解决**（CV 0.759），本工程**实测可正常运行**。
两工程的差异已系统对照并记录在 `docs/DIRECTAPP_PORT_LESSONS.md`；
不要因为 DirectAPP 用了 2.21 就认为它更"新"——逐函数对比表明 2.21 在核心算法上
没有本平台需要的改进。

## 构建（Wine + Keil C251）
- Wine prefix：`~/.local/share/c251-wine`
- UV4：`~/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe`
- 在 `firmware/DirectApp/` 下执行：
  `WINEPREFIX=~/.local/share/c251-wine wine "<UV4.exe>" -r AI8051U_DirectApp.uvproj -t <TargetName> -j0 -o /tmp/opencode/build.log`
- 只有两个 target：`DirectApp`（默认安全镜像，其 Define **必须为空**）与 `BenchRun`（台架，全部闸门宏 `=1`）。
  不要把 BenchRun 的宏塞进 DirectApp，也不要改 `Inc/direct_app.h` 里的 Bx 默认值来"临时放开"。
- 产物：`Objects/AI8051U_DirectApp.hex`、`Objects/BenchRun/AI8051U_BenchRun.hex`（HEX-386，基址 `0xFF0000`）。
- 编译后只看 `Program Size:` 和 `Error(s)` 两行；`fixme:` 开头的 Wine 输出是噪声。
- 台架变体批量构建：`cd firmware/DirectApp && python3 tools/build_variants.py [变体名...]`
  （会临时改 `.uvproj` 的 Define，结束/失败时自动还原；产物在 `bench-variants/`）。
  默认只构建 `VARIANTS` 里未退役的变体；退役变体需显式点名。
- **`bench-variants/<名字>/` 里的内容会被重编覆盖，目录名不是身份。** 所有变体都编到
  同一个 `Objects/BenchRun` 再拷进各自目录，所以「`base`」在不同时刻可能是不同的 hex。
  判断烧的是哪一版**只能看 sha256**，不能看目录名。这已经导致过连续几轮测错镜像、
  排查方向被带偏。`bench-variants/README.md` 有镜像身份表。
- **归档镜像受保护，不会被构建覆盖。** `KEEP_IMAGES` 让 `prune_retired()` 跳过它们，
  `PROTECTED_SHA` 让显式构建也拒绝覆盖（要覆盖必须加 `--force-archive`，
  只在故意重新基线化时用）。`ss15hold` 是其中之一，见「当前状态」。
- 每次构建前会清空 `Objects/BenchRun`。UV4 是增量编译，只按源文件时间戳重编；
  切换 Define 不改源文件，所以上一个变体的 `.obj` 会被链进下一个，结果依赖构建顺序。

## 静态校验
- `python3 firmware/DirectApp/tools/verify_direct_app.py`，期望 `0 failure(s)`。
  它检查工程/引脚/EEPROM/向量/闸门/串口协议，但**不能替代编译与上机验证**。
  **当前 186 checks / 8 warning / 0 failure**（回退到 `5696f4f` 之前是
  237 checks / 4 warning）。
- 回退后少掉的检查针对的是**已随回退移除的功能**（串口诊断契约、EEPROM 范围预检、
  arming tone 宏等）。它们现在以 `None`（WARN）报告而不是 FAIL，
  这样「功能不存在」保持可见，同时不掩盖真正适用的检查。
  **放宽是双向验证过的**：往 `direct_app.c` 注入 `CMPOE = 1`，
  B1 检查仍然 FAIL；还原后 PASS。
- 其中 `C-01` 校验 `ref/` 未被动过，依据 `firmware/DirectApp/tools/ref_manifest.sha256`（3480 个文件）。
  往 `ref/` 里增删任何文件后必须重算该 manifest（按路径排序、`<sha256>  <path>` 两列），否则校验恒为 FAIL。
- `C-07` 校验 `bench-variants/manifest.json` 与目录里的 hex 一致（sha256/字节数/成员）。
  该文件由 `tools/build_variants.py` 在每次构建结束时自动重算，**不要手改**；
  它一旦漂移，`C-07` 会 FAIL，而不是像 2026-11 之前那样默默引用旧镜像。
- `S-01` 校验串口调试契约：帧魔数两端一致且不撞可打印 ASCII、帧长一致、CRC 多项式一致、
  **波特率误差 ≤2%**、横幅波特率与宏一致、ISR 内不得出现 `SBUF`/`bench_diag_putc`。
- `S-02` 校验 RX 命令通道：请求魔数两端一致、`READ_MEM` 为 8 字节、
  字段偏移为 `len=byte3 / space=byte4 / addr=byte5..6`、轮询无忙等、不设 `ES`、
  命令集只含 `{0x01, 0x02}`（只读）。
  这两组检查都做过负向验证，改错会 FAIL。
- **已知的 `ref/` 与文档不一致**：`ref/AI8051U_BLDC_Project` 已从 `ref/` 删除，
  `README.md` §6 B1 第 3 条证据仍指向它（同族内容仍可在 `ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/` 找到）。
  B1 的判定结论由 2026-10-19 上机实验支撑，不依赖该目录，重开 B1 时才需要修这段引用。

## 安全闸门（最容易犯的错）
- 默认镜像永不放行电机：`DIRECT_APP_MOTOR_ENABLE_ACK=0` 且 B2–B5 未关闭时 `main()` 进入 `directAppSafeIdleLoop()` 死循环，只有心跳灯与看门狗。
- `DIRECT_APP_Bx_*_CLOSED` 只在该项**上机实测通过后**才置 1。当前 B1 已关闭（2026-10-19 手转比较器判定），B2–B5 打开；编译通过或静态检查通过都不构成关闭理由。
- `BenchRun` 里 `B2/B4/B5=1` 只表示"允许带风险上台架"，不代表问题已解决。
- 台架固件没有过流/堵转/低压保护；唯一保护是限流电源。文档不得声称保护可用。
- ADC/UART DMA 路径被故意关闭：buffer 落在 `0x010000+`，超出 16 位 DMA 地址寄存器。恢复前必须先改地址模型，不能只改宏。
- 未验证即不得声明：DShot、PWM 油门捕获、CN3 协议、遥测帧、无感闭环换相时序。

## 文档与记录
- `firmware/DirectApp/README.md` 是板级事实与阻塞项（B1–B5）的唯一权威记录；行为/结论变化时改对应章节，不要新建并行文档。
- `VALIDATION_CHECKLIST.md` 每个勾选项要附证据；`BENCHRUN.md` 是台架模式手册（上电顺序、10%/20% 限幅、EEPROM 版本、§7.x 逐项实验记录）。
- 实测记录按 `firmware/DirectApp/bench/YYYY-MM-DD-主题/README.md` 存 raw CSV/PNG/`summary.json`，并写明镜像 commit 与探头位置。
- 变体实测、勘误和假阴性追加到 `bench-variants/README.md`，不要覆盖旧结论（该文件记录了非单调占空比结论）。
- **2026-10-30 那次抖动已归因于硬件**：换板后抖动消失，`filter_level=3` 实验无改善、
  变体已删。注意这条只针对**那次抖动**（另一块板、现象是低频抖动），
  不要据此推断当前的**闭环失步**（现象是切入闭环后刮擦、无力矩、偶反转）。
  两者是不同的故障，当前这块板上 `filter_level` 仍值得用串口重新对照。
- `HANDOVER-起转失败.md` 是当前对外交接文档；`HANDOVER-低速抖动.md` 已被它取代，其提前角假设已作废，只作过程记录。

## 烧录（stcgal，不用 STC-ISP）
- 工具在 `tools/flash/`，依赖已 vendored（`vendor/stcgal` + `tqdm` + `pyserial`），**不需要 pip/venv/联网**。
  `python3 tools/flash/stcgal_flash.py --selftest` 自检，`--list` 看镜像，`--image base --run` 烧录。
  详细接线与参数理由见 `docs/FLASHING.md`。
- **每次都必须带 `--skip-options`**（脚本已内置）：写选项字节会让芯片不再启动，姊妹工程已踩过。
  **不要用 STC-ISP 手动改 EEPROM 区**，同一个原因。
- `-P stc8d -t 24000` 也不可省：芯片报未校准时钟，不给 trim 值 stcgal 直接中止。
- 固件在启动后用 `CHIPID18/24` 自行校准 HIRC 到 40 MHz（`targets.h` 对 `CPU_FREQUENCY_MHZ != 40` 有 `#error`）。
- 设置页在 `0xFFF800`（`EEPROM_START_ADD`），镜像不得侵入该保留区；`stcgal_flash.py` 会校验这一点。
- **芯片的 EEPROM 区必须为 0（全部 64 KB 当程序区）**，这是 `iap_set_address()` 用区内偏移
  能落到 `0xFFF800` 的前提。一旦分配了 EEPROM 区，手册 21.4.1 会把 IAP 地址改成区内相对，
  `0xFFF800` 越界、写入被拒、`bench_ready=0`、蜂鸣后不转。见 `docs/FLASHING.md` §5。
  不要用 STC-ISP 或 `-o` 去「试试看」改选项字节——姊妹工程写过一次，芯片不再启动。
- 板上**无复位引脚**，ISP 只在复位时进入：先跑命令，等 `Waiting for MCU`，再上电。
- **烧录前核对 `sha256` 与 `code size`**，工具会打印；对不上就停下。

## 停在 AM32 2.18 的决定（结论，细节见 `docs/AM32_221_UPGRADE_ASSESSMENT.md`）
8 个核心函数（`commutate`/`interruptRoutine`/`PeriodElapsedCallback`/`zcfoundroutine`/
`getBemfState`/`advanceincrement`/`startMotor`/`changeCompInput`）逐个对比后，2.21 没有一处
是本平台需要的算法改进：三项是 STM32 专属，一项（提前角公式）台架实测无改善，
一项（`interruptRoutine`）是**删掉卡死保护**，三项等价。

真正的障碍是结构性的：本工程 `main()` 内嵌 29 处 `directApp*` 调用（14 个符号），2.21 的
`main.c` 完全没有这些调用点。接入 2.21 = 重做适配层 + 重验整条安全链，属于重做工程。

阶段 C 的准备工作已保留并继续有效：`Mcu/8051u/Src/am32_221_contract.c`（契约符号）、
EEPROM 布局对齐 2.21（`EEPROM_VERSION 4`，字节 5-16 双视图）、
`firmware/AM32Core/upstream/` 逐字节原版。**2.21 原版随时可用于对照或将来接入。**
