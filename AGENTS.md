# AI8051U / STC32 直启 AM32 电调（Keil C251）

AM32 2.18 裁剪定制版，reset vector = `0xFF0000`、无 bootloader。

## 同一项目：飞控与电调协同开发

本仓库与 ArduPilot 飞控仓库属于同一个项目，开发与联调必须协同进行：

- 电调：`/home/Sighthesia/0_Files/Producing/Hardware/MCU/STC32/AI8051U_AM32_ESC`
- 飞控：`/home/Sighthesia/0_Files/Producing/Hardware/MCU/Infineon/ardupilot`

修改电调通信前，先读取两边的 `AGENTS.md`，核实当前分支、实际实现、
管脚映射和构建配置。帧格式、波特率/校验、节点地址、解锁和失联策略须
同时核对两端；区分已编译镜像与板上已烧录镜像。协议文档与向量生成器
保持逐字节一致，改共享契约后运行 `tools/escbus/check_sync.py`。
台架验收记录两端对应提交及固件 SHA256；单侧编译成功不能视为通信已通。

## 当前状态（2026-11-07）

**两个分支，各有已验证的可用镜像。**

| 分支 | 固件来源 | 已验证镜像 | 说明 |
|---|---|---|---|
| `main` | `5696f4f`（2.18）| `ss15hold` = `9a8aa233` | 台架基线，可复现 |
| `am32-221-upgrade` | 2.21 全部接入 | `ss15hold221` = `63fa69bb` | 正常转速、正常电流 1.1 A |

两个分支的镜像互不依赖。`ss15hold` 是唯一有长期实测记录的全速基线
（2026-11-04 起多次复烧）。

**上机前不能只看「能转」**：台架镜像把堵转/失速/低压保护全关了，
唯一保护是限流电源。详见 `docs/PRE_FLIGHT_CHECKLIST.md`。

**台架电机：12N14P、1750KV。** `BENCH_MOTOR_KV=42` 换算后是 `42*40+20 = 1700`，
与 1750KV 相差 3%，对 `low_rpm_level` 没有影响（都是 8），`high_rpm_level` 只差
2（70 vs 72），**不需要改配置**。

历史上有过 2400KV 的错配（2026-11-04 之前），当时同占空比电流是 1.41 倍、
扭矩 0.71 倍，换电机后主要问题消失。**判断「电流大 / 转速低」之前先确认装的是
哪个电机。**

（那次错配的完整记录在 `main` 分支的 `1dcdf9d`，文件
`firmware/DirectApp/bench/2026-11-04-收尾-电机KV不匹配.md`。本分支从 `5696f4f`
分出，不含该提交——需要时 `git show main:<路径>` 查看。）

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
