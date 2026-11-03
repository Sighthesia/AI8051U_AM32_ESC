# AI8051U / STC32 直启 AM32 电调（Keil C251）

AM32 2.18 裁剪定制版，reset vector = `0xFF0000`、无 bootloader，在自己的双路 BLDC 电调板上
实测可起转并闭环运行。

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
  默认只构建 `VARIANTS` 里未退役的 7 个；退役变体需显式点名。

## 静态校验
- `python3 firmware/DirectApp/tools/verify_direct_app.py`，期望 `0 failure(s)`（4 条 warning 是已确认的 DMA 地址问题）。
  它检查工程/引脚/EEPROM/向量/闸门，但**不能替代编译与上机验证**。当前 198 checks。
- 其中 `C-01` 校验 `ref/` 未被动过，依据 `firmware/DirectApp/tools/ref_manifest.sha256`（3480 个文件）。
  往 `ref/` 里增删任何文件后必须重算该 manifest（按路径排序、`<sha256>  <path>` 两列），否则校验恒为 FAIL。
- `C-07` 校验 `bench-variants/manifest.json` 与目录里的 hex 一致（sha256/字节数/成员）。
  该文件由 `tools/build_variants.py` 在每次构建结束时自动重算，**不要手改**；
  它一旦漂移，`C-07` 会 FAIL，而不是像 2026-11 之前那样默默引用旧镜像。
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
- **抖动问题已归因于硬件**：2026-10-30 换板后抖动消失，`filter_level=3` 实验无改善、变体已删。不要再往过零确认深度方向挖（`bench-variants/README.md`）。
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
- 板上**无复位引脚**，ISP 只在复位时进入：先跑命令，等 `Waiting for MCU`，再上电。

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
