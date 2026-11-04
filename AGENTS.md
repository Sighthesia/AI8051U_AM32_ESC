# AI8051U / STC32 直启 AM32 电调（Keil C251）

AM32 2.18 裁剪定制版，reset vector = `0xFF0000`、无 bootloader。

## 当前状态（2026-11-04，先读这节）

**闭环尚不可用。** 开环能起转，切入闭环后高频电磁刮擦声、力矩弱、偶有反转。
EEPROM/设置页问题已解决（帧里 `ready=1`），瓶颈在**过零判定**。

### 镜像与实测的对应关系（不要把这两行搞混）

| sha（前16） | code | 实测 | 代码特征 |
|---|---|---|---|
| `342f1f66` | 15751 | **能转但不稳**：起转困难，开环小幅转动后刮擦无力矩，约数秒后突然可起转并平稳 | `EEPROM_VERSION 4`、`BENCH_EEPROM_VERSION=EEPROM_VERSION`、IAP 区内偏移、nFAULT 1 ms 消抖 |
| `30c058d2` | 15451 | **不转**：蜂鸣、无 LED | `EEPROM_VERSION 2`、`BENCH_EEPROM_VERSION 1`、IAP 绝对地址、无消抖、无闪码 |

`30c058d2` 是 `c2e73b7`..`fa1391e` 期间未变的镜像，`BENCHRUN.md` §7.16 记它
「正常转动」——那是 **2026-10-21 在另一块板**上的结论。当前这块板上它不转，
因为设置页写入失败（`bench_ready=0`，且该版本没有失败闪码，所以只有蜂鸣）。

**结论：文档里"可靠"的镜像在现在这块板上不可靠；真正观察到转动的是改过的
`342f1f66`。** 不要再用「文档说它正常」来推断当前板子的行为。

### 当前源码的配置

`firmware/` 工作树现在是 `342f1f66` 之后的状态：
`EEPROM_VERSION 4`、`BENCH_EEPROM_VERSION=EEPROM_VERSION`、**IAP 用区内偏移**
（`iap_set_address()` 减 `EEPROM_START_ADD`）、`read_flash_bin()` 用绝对地址
（far MOV，两者地址空间不同是**故意的**，见 `docs/FLASHING.md` §5）。

### 闭环问题的已知方向

用户抓到的帧 `flags=RSXA-O`：`ready=1`、`running=0`、`old_routine=1`，且
`ci=206 µs`（远小于 2000 阈值）。说明**进过闭环又退回**，典型是比较器丢边沿。

未标定项（都在 `firmware/DirectApp/README.md` §9 第 7 项）：
- `filter_level = 0`：一次确认都不做，第一个边沿就接受
- `CMPCR2 = 41` 数字滤波延迟从未标定
- 逐相 CMP+ 映射（P4.6/P5.0/P5.1 ↔ A/B/C）从未验证

`bench-variants/README.md` 记过 `filter_level=3` 无改善，但那是**另一块抖动板**上
针对「抖动」做的，与当前「闭环失步」不是同一现象，值得用串口重新对照。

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

## 静态校验
- `python3 firmware/DirectApp/tools/verify_direct_app.py`，期望 `0 failure(s)`（4 条 warning 是已确认的 DMA 地址问题）。
  它检查工程/引脚/EEPROM/向量/闸门/串口协议，但**不能替代编译与上机验证**。当前 225 checks。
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
