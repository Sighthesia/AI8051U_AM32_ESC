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
  **当前 185 checks / 7 warning / 0 failure**（回退到 `5696f4f` 之前是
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

## 同一项目：飞控与电调协同开发

本仓库与 ArduPilot 飞控仓库属于同一个项目，开发与联调必须协同进行：

- 电调：`/home/Sighthesia/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC`
- 飞控：`/home/Sighthesia/0_Files/Producing/Hardware/MCU/Infineon/ardupilot`

修改电调通信前，先读取两边的 `AGENTS.md`，核实当前分支、实际实现、
管脚映射和构建配置。帧格式、波特率/校验、节点地址、解锁和失联策略须
同时核对两端；区分已编译镜像与板上已烧录镜像。协议文档与向量生成器
保持逐字节一致，改共享契约后运行 `tools/escbus/check_sync.py`。
台架验收记录两端对应提交及固件 SHA256；单侧编译成功不能视为通信已通。

## ESC Bus 串口总线：实现到了哪一步（2026-11-08）

与飞控对接的双向总线协议，协议文本见 `docs/ESC_BUS_PROTOCOL.md`。

| 层 | 状态 |
|---|---|
| 帧编解码 + CRC16 + 接收状态机 | ✅ `firmware/Src/escbus.c` |
| TEL 组装 + 分段发送 | ✅ `firmware/Src/escbus_tx.c` |
| UART 接入 / 油门 / 超时 | ✅ `firmware/Src/escbus_app.c` |
| 参数通道（PARAM_REQ/RSP）| ⬜ 未实现 |
| 节点管理（NODE_CMD/NODE_INFO）| ⬜ 未实现 |
| 飞控侧驱动 | 已有 `AP_ESCBase`（协议 52），位于飞控 `master`；须核实当前工作分支和板上镜像是否包含它 |

**默认关闭**：`ESC_BUS_ENABLED = 0`（`firmware/Inc/targets.h`）。关闭时
`escbus.c` / `escbus_tx.c` 整体不编译进来，code 与改动前完全相同（14402）。
启用步骤见 `docs/ESC_BUS_PROTOCOL.md` §9.1。

**默认关的原因**：`uart.c` 当前配的是 **8-O-1**（`SCON = 0xD0` 是模式 3，
`USARTCR2 = 0x06` 开奇校验），而协议按 8N1 写的。要么在飞控侧调
`configure_parity(1)`，要么把电调改回 `SCON = 0x50` + `USARTCR2 = 0x00`。
这一条没定之前不开关。

**CN3 单向接收镜像**（电调只听、不发 TEL）：`ESC_BUS_P16_RX`（P1.6 / CN3.2，
普通 8-O-1）与 `ESC_BUS_P17_RX_EXPERIMENT`（P1.7 / CN3.1，HDSEL，未证实）都
默认 0，共用 `ESC_BUS_EXTERNAL_RX` 这条接收路径（ISR ring + 前台解析 +
台架油门注入关闭 + SERIAL_IN）。构建见
`python3 firmware/DirectApp/tools/build_escbus_rx.py --pin16`，说明见
`docs/ESC_BUS_EXTERNAL_RX.md`。

**TEL 不用 TX 中断**，而是主环每 tick 写一个字节（一帧 22 字节跨 22 个
tick = 1.1 ms，每 tick 开销约 0.5 µs）。回传延迟不重要，而中断会在换相
比较器中断之间随机插入引入抖动。详见协议文档 §9.2。

## 文档索引

**按问题查，不要从头读。**

### 要动手做某件事

| 要做 | 读 |
|---|---|
| 构建固件 | 本文 §构建 |
| 烧录 | 本文 §烧录、`docs/FLASHING.md` |
| 上机前检查 | **`docs/PRE_FLIGHT_CHECKLIST.md`** |
| 恢复某个功能 / 换 AM32 版本 | `firmware/AM32Core/compat/README.md` |
| 接 AM32 2.21（新分支）| `docs/AM32_221_HOOK_DESIGN.md`、`docs/AM32_221_UPGRADE_ASSESSMENT.md` |
| **实现串口总线协议（与飞控对接）** | **`docs/ESC_BUS_PROTOCOL.md`**（两仓库各一份，必须同步） |
| 电调接 CN3 单向收（P1.6 / P1.7）| `docs/ESC_BUS_EXTERNAL_RX.md` |

### 遇到问题

| 症状 | 读 |
|---|---|
| **不确定该往哪查，或症状像硬件故障** | **`docs/AI8051U_ESC_PITFALLS.md`**（按"症状→根因→判据"速查，先看它的附录顺序）|
| **电机不转 / 低速 / 电流异常 / 抖动** | **`docs/AM32_221_PORTING_PITFALLS.md`**（先看第一节）|
| 镜像行为与预期不符 | 本文 §排查方法论 |
| 串口调试 | `docs/SERIAL_DEBUG.md`、`docs/SERIAL_DEBUG_RATIONALE.md` |
| 串口总线协议两侧不一致 | `python3 tools/escbus/check_sync.py` |
| 改 `escbus.c` 后验证 | `python3 tools/escbus/run_host_tests.py` |
| 比较器 / B1 相关 | `firmware/DirectApp/README.md` §6 |
| 姊妹工程的教训 | `docs/DIRECTAPP_PORT_LESSONS.md` |
| **全部踩过的坑与测量陷阱（总表）** | **`docs/AI8051U_ESC_PITFALLS.md`** |

### 想了解背景

| 主题 | 读 |
|---|---|
| 2.21 移植做了什么、踩了什么 | `docs/AM32_221_PROGRESS.md` |
| 为什么停在 2.18 的算法层面 | `docs/AM32_221_UPGRADE_ASSESSMENT.md` |
| EDATA 掉速问题（未解，已备论坛提问稿）| `docs/STC_FORUM_QUESTION_EDATA_SPEED.md` |
| AM32 来源与许可证边界 | `docs/AM32_CHANGELOG.md` |

## 排查方法论

**这一节留在入口，因为它是所有排查的前提。**

### 先测量，再改代码

2026-11-05 为了找回速度做了七次「改一处、烧一次」的实验，**全部失败**。
每一次都基于一个看似合理的假设，每次消耗一次编译和一次烧录。

**正确顺序是：先用串口读出实际数值，再决定改什么。**

### 单次观测不是结论

曾经把「EDATA 布局决定转速」写进文档并提交，依据是某个变体测到低速。
**复测同一个 hex 得到全速**，结论当场作废。

**任何「某变量/某地址导致低速」的判断，至少复测一次再写进文档。**

### 诊断代码会改变被测行为

串口输出是阻塞的。实测：200 字节 @115200 = **17.4 ms**，而主循环约 50 µs。
**开诊断和不开诊断的数据不能混比。**

### 混用两套约定是最难查的一类

`rising = step % 2` 在两版代码里文字完全相同，但 2.21 的 `step` 是 1..6、
原版是 0..5，所以含义相反。**「逐字相同」不等于「语义相同」。**

排查方法：切到新代码后发现某功能不对，先 `grep` 它依赖的全局变量，
看**唯一赋值点是否在 `#if 0` 屏蔽的函数里**。这个形状已经踩过两次
（`temp_advance`、`polling_mode_changeover`）。

### 用 `.map` 看谁是谁

```fish
grep -E "\?PR?<函数名>\?" Listings/BenchRun/AI8051U_BenchRun.map | grep INSEG
# ?PR?COMMUTATE?_?MAIN        <- 来自 main.c
# ?PR?COMMUTATE?_?COMMUTATE   <- 来自 commutate.c
```

混用两个模块的同名函数时，这是唯一可靠的判断方式。

### 不要执行破坏性验证

为了「验证保护机制有效」而**两次真的覆盖了基线镜像**。

**检查代码路径，不要执行那个分支。** 恢复靠
`git checkout HEAD -- firmware/DirectApp/bench-variants/ss15hold/`，
然后重建 `manifest.json`（sha 会被一起改掉）。

## 仓库结构

- `firmware/` — 固件源码（`Src/`、`Inc/`、`Mcu/8051u/`）。板级引脚/通道的**唯一入口**是 `firmware/Inc/targets.h`。
- `firmware/DirectApp/` — 唯一 Keil 工程 `AI8051U_DirectApp.uvproj`、板级文档、静态校验脚本、台架记录。
- `firmware/AM32Core/upstream/` — AM32 2.21 **逐字节原版**（35 文件，**不参与构建**，只作参照与 provenance 校验）。
- `firmware/AM32Core/compat/` — 适配层说明（`README.md`）与名字映射头文件。**没有 main.c 副本**。
- `ref/` — 只读上游参考（761 MB）。**禁止修改、暂存或提交**（`.gitignore` 已忽略）。
- `.specs/2026-10-18-ai8051u-am32-direct-app-migration.md` — 验收契约 AC-01..AC-11。
- `.agents/skills/siglent-sds800xhd-control/` — 台架示波器（Siglent SDS824X HD，TCP 5025）。

## 构建（Wine + Keil C251）

- Wine prefix：`~/.local/share/c251-wine`
- UV4：`~/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe`
- 只有两个 target：`DirectApp`（默认安全镜像，其 Define **必须为空**）与 `BenchRun`（台架，全部闸门宏 `=1`）。

```fish
# 台架变体批量构建
cd firmware/DirectApp && python3 tools/build_variants.py [变体名...]

# 安全镜像（不驱动电机）
cd firmware/DirectApp && python3 tools/build_directapp.py
```

- 编译后只看 `Program Size:` 和 `Error(s)` 两行；`fixme:` 开头的 Wine 输出是噪声。
- **`bench-variants/<名字>/` 里的内容会被重编覆盖，目录名不是身份。** 判断烧的是哪一版
  **只能看 sha256**，不能看目录名。这已经导致过连续几轮测错镜像。
- 归档镜像受保护：`KEEP_IMAGES` 让 `prune_retired()` 跳过，`PROTECTED_SHA` 让显式构建
  也拒绝覆盖（要覆盖必须 `--force-archive <名字>`，不是裸开关）。
- **每次构建前清空 `Objects/BenchRun`**（脚本已做）：UV4 是增量编译，切换 Define
  不改源文件，上一个变体的 `.obj` 会被链进下一个。

## 静态校验

```fish
python3 firmware/DirectApp/tools/verify_direct_app.py    # 期望 0 failure(s)
python3 tools/am32_provenance.py --check                  # 期望 PASS（36 文件）
python3 tools/am32_upgrade_diff.py --port-only            # 本工程改了哪些函数
python3 tools/escbus/check_sync.py                        # 协议文档两仓库一致 + 帧向量自洽
python3 tools/escbus/run_host_tests.py                    # ESC Bus 收发层宿主机测试
```

**`check_sync.py` 必须为 PASS。** 协议文档在飞控仓库和本仓库各一份，
`check_sync.py` 同时检查三件事：两份文档字节相同、两份 `gen_vectors.py` 相同、
文档里引用的每一帧（含线上时间列）都等于生成器输出。改协议时先改
`tools/escbus/gen_vectors.py`，再重新生成文档表格，否则它会 FAIL。

**`run_host_tests.py` 编译的是 `firmware/Src/escbus.c` 与 `escbus_tx.c`
本身，不是副本。** 用 `-std=c90 -Werror -Wconversion`，能在上机前拓出
C90 违规、整数溢出、回环规则被删这类问题。改动这两个文件后必须重跑。

**当前 227 checks / 9 warning / 0 failure**（含 `E-01..E-07` 共 38 项
ESC Bus 契约检查），宿主机测试 130 checks。

**新契约必须配负向验证**：注入错误 → 检查 FAIL → 还原 → PASS。
已这样验证过的有：`C-07`（基线 sha）、`C-08`（副本复现）、`C-09`（相函数读设置）、
`B1`（`CMPOE`）、`AC-07`（nFAULT 分工）、`E-02`（R30 回环规则）、
`E-03`（超时不调 `NVIC_SystemReset`）、`E-04`（默认关闭）、
`E-07`（TI 轮询阻塞 / CRC 先算后覆盖 last_seq / 发射器忙时覆盖）。

宿主机测试也做过负向验证：删回环检查 / 按 LEN 跳 / CRC 漏掉帧头 /
油门换算用 16 位（`255*1000` 溢出）/ 忽略 `can_write` / CRC 先算后盖
`last_seq` / 收尾不清 `active` —— 全部让测试报错。

几个容易误解的检查：

| 检查 | 为什么 WARN 或 FAIL 是预期的 |
|---|---|
| `C-07` EDATA 栈起点 | 老变体没有该字段；**它不是已证实的判据** |
| `mcu_symbol_audit.py` 报 GAPS | 那是接 2.21 才需要的契约形状，不是缺陷 |

`C-01` 校验 `ref/` 未被动过，依据 `firmware/DirectApp/tools/ref_manifest.sha256`
（3480 个文件）。**往 `ref/` 里增删任何文件后必须重算该 manifest**
（按路径排序、`<sha256>  <path>` 两列），否则 `C-01` 恒为 FAIL。

## 安全闸门（最容易犯的错）

- 默认镜像永不放行电机：`DIRECT_APP_MOTOR_ENABLE_ACK=0` 且 B2–B5 未关闭时
  `main()` 进入 `directAppSafeIdleLoop()` 死循环，只有心跳灯与看门狗。
- `DIRECT_APP_Bx_*_CLOSED` 只在该项**上机实测通过后**才置 1。B1 已关闭
  （2026-10-19 手转比较器判定），B2–B5 打开。
- **nFAULT 由 DRV8320H 硬件关断，固件只监控**（`direct_app_nfault_asserted`），
  不在 `directAppMotorEnablePermitted()` 里软件拒绝一次。
- **`BenchRun` 里 `B2/B4/B5=1` 只表示「允许带风险上台架」，不代表问题已解决。**
- 台架固件没有过流/堵转/低压保护；唯一保护是限流电源。文档不得声称保护可用。
- ADC/UART DMA 路径被故意关闭：buffer 落在 `0x010000+`，超出 16 位 DMA 地址寄存器。

## 烧录（stcgal，不用 STC-ISP）

```fish
python3 tools/flash/stcgal_flash.py --image <名字> --run [--baud 57600]
```

- 工具在 `tools/flash/`，依赖已 vendored，**不需要 pip/venv/联网**。
- **每次都必须带 `--skip-options`**（脚本已内置）：写选项字节会让芯片不再启动。
- **不要用 STC-ISP 手动改 EEPROM 区**，同一个原因。
- `-P stc8d -t 24000` 不可省：芯片报未校准时钟，不给 trim 值 stcgal 直接中止。
- **芯片的 EEPROM 区必须为 0（全部 64 KB 当程序区）**，这是 `iap_set_address()`
  用区内偏移能落到 `0xFFF800` 的前提。一旦分配了 EEPROM 区，手册 21.4.1 会把 IAP
  地址改成区内相对，`0xFFF800` 越界、写入被拒、`bench_ready=0`、蜂鸣后不转。
  见 `docs/FLASHING.md` §5。
- 板上**无复位引脚**：先跑命令，等 `Waiting for MCU`，再上电。
- **烧录前核对 `sha256` 与 `code size`**，工具会打印并与 manifest 交叉校验，对不上直接拒绝。
- **默认不跑 probe**：probe 结束会发复位命令把芯片踢出 ISP，之后的 flash 需要二次上电。
  要单独探测接线用 `--probe-only`。

## 与姊妹工程的关系

`AI8051U_AM32_ESC_DirectAPP` 是同一硬件的另一条路线（AM32 2.21 原版 + 自研
`AM32Port/` 适配层）。它**能起转但闭环换相抖动未解决**，本工程**实测可正常运行**。
差异已系统对照并记录在 `docs/DIRECTAPP_PORT_LESSONS.md`。

## STC32/AI8051U IAP: addresses are EEPROM offsets, not code addresses

Reference manual 18.3: "使用 IAP 方式时，地址数据为 EEPROM 的目标地址，地址从 0000
开始" — `IAP_ADDRE/H/L` carry the **offset inside the EEPROM data area**, which
starts at 0. `MOV` reads use `FE:0000 + offset`; `IAP_ADDRE` is therefore always
0 for a data area of at most 64 K.

The data area is the **top** `EEPROM大小` bytes of flash (ISP download option):

```
code address A  <->  EEPROM offset A - (0x1000000 - EEPROM大小)
```

Consequences measured on hardware, after a long detour:

- Writing code-space addresses into the IAP registers makes every erase/program
  land at the wrong offset: `0xFF5000` becomes offset `0x5000`, which is only
  valid while the data area is at least 20 K. This looked like "the chip refuses
  to erase" and produced weeks of contradictory masks.
- An offset beyond the data area is not merely refused: writing one hung the
  core until power cycle (the old `0xFFFA00` identity-page hazard).
- `write_range_ok()` must therefore validate against the data area
  (`[0x1000000 - size, 0x1000000)`), not against `APP_ORIGIN`.
- The ISP option must match `BOOTLOADER_IAP_C251_EEPROM_BYTES`. 44 K puts the
  base exactly at `0xFF5000`, so the existing layout needs no change; other
  sizes move `APP_ORIGIN` and force a BootApp relink.

Erasing the whole window and reading `series` back is the only trustworthy
check; an ACK of "ACCEPTED, series 0" does not prove that pages were erased.

## Maintenance sessions latch: one refused request needs a power cycle

`escupdate_maint_lock_down()` runs on every refusal, so after a single rejected
request the gate stops answering `LOCK`. On the wire this shows up as `BEGIN`
timing out (FC status 4) and every later `ERASE` coming back `REJECTED`, which
looks like a protocol bug but is the fail-closed design working as written.
Only a power cycle clears it, because the latch is RAM.

Two consequences for testing:

- Judge a session by the FIRST round after power-up; a failure in round N
  invalidates every measurement in round N+1 on the same power cycle.
- `ASSIGN` uses the provisioning path and keeps working while maintenance is
  latched, so "assign works, begin times out" is the signature of a latched
  gate rather than a broken node address.

## Bench harness: SWD reads halt the flight controller

Every `pyocd ... --connect attach` (and the helper scripts under
`Tools/scripts/` on the FC side) halts the CM7 core. While it is halted the FC
stops transmitting, so the console looks dead and the ESC appears to have
"stopped announcing". Three separate conclusions in one session were wrong for
this reason.

Treat any measurement taken through SWD as a snapshot and **reset the FC
afterwards** (`pyocd cmd -c "core 1" -c "reset" -c "go"`) before drawing a
conclusion from serial traffic.

## Bench lessons: ESC Bus update path (2026-11)

Measured on the UluluDriveDayun board with the loader flashed over STC-ISP.

- **A stale manifest blocks ERASE for good.** `ERASE` stalled at the 20 s window
  until the merged image was re-flashed over ISP; the following `ERASE`
  completed in 2.5 s. A manifest left in the pending state by an interrupted
  VERIFY makes every later erase refuse, and the refusal is *silent* (the node
  stops answering rather than returning an error).
- **Frame loss is real and unrecoverable by the flight controller alone.** The
  flight controller sends CTRL every 1 ms, and the loader polls its UART while
  it programs a chunk, so a maintenance frame can be dropped mid-word. With a
  fixed 5 s window a single loss ended the session; a chunk that stalls must be
  retried, and the flight controller only re-sends an *identical* request while
  it is still outstanding.
- **Node ID lives in RAM only.** After any reset the ESC answers provisioning
  from `0x0E` again; a maintenance request addressed to its old node is ignored.
  `ASSIGN` must therefore follow every power cycle, not every update.
- **The boot window is now only a boot-shim delay.** `BOOT_WINDOW_TIMEOUT_US`
  was two minutes while a ground station still had to open a maintenance
  session; that field-update path is retired, so the window is 2 s and the
  loader hands off to a committed BootApp.  A node with no valid manifest
  stays in the loader instead of booting.  The application only answers
  maintenance when it was built with `ESC_BUS_BOOTAPP_MAINT=1`, which the
  release BootApp images have.
- **The maintenance stack cannot grow freely.** The loader must stay below
  `0xFF5000`; at the time of writing `code=20039` with ~270 bytes of headroom,
  so every diagnostic added for the bench has to displace something else. Two
  instruments were removed once their question was answered: the LED frequency
  code for the reset cause, and the `100 + reason` encoding for a refused ERASE.

### The loader's stack is the maintenance path's real limit

`?STACK` in the loader map was `0x100` (256 bytes) while the `VERIFY -> manifest
commit` chain needs roughly 340: three 24-byte record buffers in
`bootloader_iap_manifest_commit` plus the full-image CRC read underneath.  An
overflow lands in the maintenance adapter's file-scope EDATA (`Ready`, `Node`,
the gate with its `ops` pointers), after which every maintenance frame is
`IGNORED` while provisioning still works - the "BEGIN times out, ASSIGN still
answers" signature that was previously blamed on a reset.

The commit frame now uses one record buffer (byte-at-a-time compare and
readback) and no longer repeats the full-image CRC, which the gate already
checked.  `?STACK` cannot simply be enlarged: the loader links no C251 startup
of its own, so declaring a bigger `?STACK` segment in `bootloader_vectors.a51`
changes the map but produces a byte-identical image - nothing ever points SP at
it.  Treat the 256-byte default as the budget and keep every maintenance chain
under it.

## A silent node: the measurement order that actually separates the causes (2026-11)

A node that stops answering after a failed update is the most expensive symptom
this bench produces, because every candidate (flash state, stack, reset,
wiring) looks identical from the flight controller: `discover` returns
`0 ESC answered` and nothing else.  This is the order that resolves it.

**1. Prove the flight controller transmits.** Read the ESC-bus pins directly;
do not infer it from a completed round:

```
PRT13_IN  = 0x00000101   P13.0 (RX) idle high, P13.1 (TX) idle high
PRT13_CFG = 0x0000006A   P13.0 PULLUP+IN_EN, P13.1 STRONG (driving)
```

and on the scope, C1 on the flight-controller TX shows `PKPK 3.39 V`,
`MAX 3.33`, `MIN -0.06`, `FREQ 250 kHz` - a full-swing UART stream.  A
`0 ESC answered` reply is only meaningful once this holds.

**2. Prove whether the ESC transmits.** C2 on the ESC TX pin: `PKPK 0.32 V`,
`MAX 3.40`, `MIN 3.08`, `FREQ 22.9 kHz` means the line sits at its idle high
level and carries only crosstalk.  No frame ever leaves the ESC.

**3. Prove whether the ESC receives at all.** Neither of the above answers
this, and a multimeter cannot either: continuity says the wire is connected,
not that the UART is sampling it.  A bench loader that toggles the lamp from the
receive path answers it - steady lamp means no byte has ever arrived, a ~7.6 Hz
blink means bytes arrive, ~30 Hz means at least one frame decoded (commits
`fdc1869`, `00e9164`).  On this board the ESC **did** blink, so the flight
controller's frames reach the ESC and the fault is in decode/filter or in the
ESC's transmit path, not in the harness.

**4. Only then suspect flash state.** These were eliminated one measurement at a
time, each costing a flash cycle: the identity page is never written; erasing
the EEPROM data area through STC-ISP and re-flashing the merged image changed
nothing; the loader's window checks pass (`code=20276`, `highest=0xFF4F9E`);
`SERIAL3_BAUD=500` (500 kbaud) still matches `SERIAL3_PROTOCOL=52`; the option
bytes are IRC 40.000 MHz with a 44 K EEPROM, so the baud divisor is right.  Two
of those had already been blamed once and were wrong.

**5. Never trust a "hardware is fine" claim that was not measured on the failing
direction.** Continuity, a steady lamp, and a completed provisioning round all
hold for a node that receives nothing, for a node that receives garbage, and for
a node whose transmitter is dead.

### Transport notes for this bench

`/dev/ttyACM0` is the DAPLink CDC and delivers 1-5 heartbeats per 8 s.  Two
shipped windows are too short for it and produce failures that read like node
faults: `provision_esc.py` waits 1.0 s for a discover answer and 5 s for the
`SERIAL3_PROTOCOL` parameter, and the uploader aborts the whole session when one
DATA chunk misses its 10 s reply.  Raise those windows or retry; the flight
controller already treats a byte-identical outstanding request as a
retransmission, so re-sending the same chunk is safe.

The CH340 is a `/dev/ttyUSB*` device only when it is **not** attached to a
running VM: `lsusb` shows `1a86:7523` while no `ttyUSB` node exists when its
interface is bound to `usbfs` by libvirt passthrough.

### "The ESC stopped answering" was a silent flight controller, twice

Two separate week-long investigations on this bench ended at the same place: the
ESC was fine and the flight controller had stopped transmitting.  Recorded so the
next session starts with the measurement instead of the hypothesis.

- Once it was an unfinished ESC Bus update session: `AP_ESCBase` suppresses the
  1 kHz `CTRL` cadence while a session holds the bus, so one `BEGIN` without a
  terminal result silences every throttle frame until the flight controller is
  reset.  See the sibling repository's `AGENTS.md`.
- Once it was the layout: the application lived at `0xFF5000` on the assumption
  that this is the EEPROM data-area base, while the ISP and the vendored stcgal
  both put `CODE` at `0xFF0000` and `EEPROM` at `0xFE0000`.  With a 44 K EEPROM
  the code area is 20 KiB, so a write past byte 20480 was rejected (stcgal failed
  at exactly 32.5 %) and the loader never found a valid image.  The deployed
  firmware is now one standalone image at `0xFF0000` with EEPROM set to 0 K.

The measurement that settles both in under a minute: put the scope on the
flight controller's ESC-bus TX pin and on the ESC's TX pin at the same time.  A
constantly high TX pin means nobody is transmitting, which no amount of
firmware reading will tell you.

### Measuring a six-node bench: `ESC_TELEMETRY_1_TO_4` only carries ESC 1..4

One full round of debugging concluded "nodes 5 and 6 never spin" from the flight
controller's telemetry.  They were spinning; the readout was blind.  ArduPilot
splits ESC telemetry into `ESC_TELEMETRY_1_TO_4` (11030) and
`ESC_TELEMETRY_5_TO_8` (11031), and a script that requests only 11030 can never
see nodes whose servo channel maps to ESC index 5 or 6.  Request both intervals
before drawing any conclusion about a node being dead.

The same round also showed that a single TEL sample is not a fault verdict:
`DRV8320H` `nFAULT` and the startup BEMF timeout both pulse while the bridge
switches, so `STALL` and `DRIVER_FAULT` are now published only after eight
consecutive samples (~50 ms) and drop as soon as the condition clears.

### Things that silently break the closed loop, in the order they bit

1. **`AI8051U_32_MDU32.LIB` is not re-entrant.**  `?C?LIMUL` / `?C?SLDIV` write
   shared SFRs and do not mask interrupts, so a multiplication in `while(1)`
   that `TMR4` preempts corrupts both results.  Symptom: `average_interval`
   garbage -> false `DESYNC` -> `running = 0`, plus wild `e_rpm` spikes and an
   over-long comparator ISR (`BAD_CRC`).  Mask `ET4` around every foreground
   multiply/divide, and do it at a 1 kHz tick rather than every pass: masking on
   every pass costs ~60 % of the 20 kHz window and slows open-loop BEMF polling.
2. **Per-byte UART interrupts at 500 kbaud** preempt the 20 kHz loop every 22 us.
   The receive and transmit paths now use hardware `DMA_UR1R` / `DMA_UR1T` with
   `ES = 0`, `UR1RIE = 0`, `UR1TIE = 0`, so the CPU takes zero UART interrupts.
   Buffers must live in XDATA: the DMA address registers are 16 bit and the
   buffers sit at `0x010000`-relative offsets.
3. **Stale settings in `0xFFF800`.**  Bench images call `saveEEpromSettings()`, so
   a board that was ever flashed with one keeps that block forever.  A leftover
   `limits.current` or `limits.temperature` makes a correct release image report
   `OVER_CURRENT` and refuse to spin.  Fixed-identity release images now apply
   the verified production block unconditionally; the sector cannot change motor
   behaviour.
4. **Restarting without clearing commutation state.**  `ARM=0` and the link
   timeout must also reset `old_routine`, `zero_crosses`, `desync_check`,
   `commutation_interval`, `average_interval` and `commutation_intervals[]`.
   Leaving them at the values from a previous closed-loop run makes the next
   start skip the startup duty clamp and desync immediately.
5. **The startup duty clamp must also cover open-loop polling.**  Clamp to
   `startup_max_duty_cycle` while `old_routine` is set, not only while
   `zero_crosses < 30`, otherwise an 18 %+ step command stalls the rotor before
   the comparator path locks in.

### ESC Bus link rate, as measured from the flight controller

The flight controller sustains **≈643 CTRL frames/s** (632–657 over repeated
one-second samples), not the 1 kHz its cadence is configured for; the limit is
`AP_ESCBase::thread()`'s per-iteration `delay_microseconds(100)`, not the wire
(16 B at 500 kbaud 8-O-1 allows ≈2840 frames/s).  `CTRL` is broadcast, so every
node still sees ≈643 throttle updates per second, which is ample.  Raising it
needs a change on the flight-controller side; shrinking the constants there
starves the vehicle loop.  See the sibling repository's `AGENTS.md`.

### 仓库位置与配套仓库（2026-12 起）

本仓固定检出在 `~/0_Files/Projects/Drone/AI8051U_AM32_ESC`（GitHub
`Sighthesia/AI8051U_AM32_ESC`，私有）。配套的飞控仓是同级的
`~/0_Files/Projects/Drone/ardupilot`（GitHub `Sighthesia/ardupilot`，fork）。

- **两侧协议文件必须逐字节一致**：
  `python3 tools/escbus/check_sync.py --other ~/0_Files/Projects/Drone/ardupilot`。
  但飞控主仓常驻检出的是特性分支，它的副本落后是正常的——协议配套的是它的
  **`master`**；要校验就临时 `git worktree add /tmp/ap-master master`，对着那里跑。
- **不再有常驻 worktree**。需要并行开发时
  `git worktree add ~/0_Files/Projects/Drone/worktrees/esc/<名字> <分支>`，用完删掉；
  历史 worktree 的 SHA 与恢复命令见 `../worktrees/RETIRED.md`。
- 电调侧全部踩过的坑（含测量陷阱）见 `docs/AI8051U_ESC_PITFALLS.md`。
