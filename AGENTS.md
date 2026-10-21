# AI8051U / STC32 直启 AM32 电调（Keil C251）

## 仓库结构
- `firmware/` — 固件源码（`Src/`、`Inc/`、`Mcu/8051u/`）。板级引脚/通道的**唯一入口**是 `firmware/Inc/targets.h`。
- `firmware/DirectApp/` — 唯一 Keil 工程 `AI8051U_DirectApp.uvproj`、板级文档、静态校验脚本、台架记录。
- `ref/` — 只读上游参考（约 926 MB：AM32、Icey7122 移植、SeekFree 例程、网表）。**禁止修改、暂存或提交**（`.gitignore` 已忽略）。
- `.specs/2026-10-18-ai8051u-am32-direct-app-migration.md` — 验收契约 AC-01..AC-11，动代码/文档前先对照。
- `.agents/skills/siglent-sds800xhd-control/` — 台架示波器（Siglent SDS824X HD，TCP 5025）操作技能。

## 构建（Wine + Keil C251）
- Wine prefix：`~/.local/share/c251-wine`
- UV4：`~/.local/share/c251-wine/drive_c/users/Sighthesia/AppData/Local/Keil_v5/UV4/UV4.exe`
- 在 `firmware/DirectApp/` 下执行：
  `WINEPREFIX=~/.local/share/c251-wine wine "<UV4.exe>" -r AI8051U_DirectApp.uvproj -t <TargetName> -j0 -o /tmp/opencode/build.log`
- 只有两个 target：`DirectApp`（默认安全镜像，其 Define **必须为空**）与 `BenchRun`（台架，全部闸门宏 `=1`）。
  不要把 BenchRun 的宏塞进 DirectApp，也不要改 `Inc/direct_app.h` 里的 Bx 默认值来“临时放开”。
- 产物：`Objects/AI8051U_DirectApp.hex`、`Objects/BenchRun/AI8051U_BenchRun.hex`（HEX-386，基址 `0xFF0000`）。
- 编译后只看 `Program Size:` 和 `Error(s)` 两行；`fixme:` 开头的 Wine 输出是噪声。
- 台架变体批量构建：`cd firmware/DirectApp && python3 tools/build_variants.py [变体名...]`
  （会临时改 `.uvproj` 的 Define，结束/失败时自动还原；产物在 `bench-variants/`）。

## 静态校验
- `python3 firmware/DirectApp/tools/verify_direct_app.py`，期望 `0 failure(s)`（少量 warning 是已确认的 DMA 地址问题）。
  它检查工程/引脚/EEPROM/向量/闸门，但**不能替代编译与上机验证**。

## 安全闸门（最容易犯的错）
- 默认镜像永不放行电机：`DIRECT_APP_MOTOR_ENABLE_ACK=0` 且 B2–B5 未关闭时 `main()` 进入 `directAppSafeIdleLoop()` 死循环，只有心跳灯与看门狗。
- `DIRECT_APP_Bx_*_CLOSED` 只在该项**上机实测通过后**才置 1。当前 B1 已关闭（2026-10-19 手转比较器判定），B2–B5 打开；编译通过或静态检查通过都不构成关闭理由。
- `BenchRun` 里 `B2/B4/B5=1` 只表示“允许带风险上台架”，不代表问题已解决。
- 台架固件没有过流/堵转/低压保护；唯一保护是限流电源。文档不得声称保护可用。
- ADC/UART DMA 路径被故意关闭：buffer 落在 `0x010000+`，超出 16 位 DMA 地址寄存器。恢复前必须先改地址模型，不能只改宏。
- 未验证即不得声明：DShot、PWM 油门捕获、CN3 协议、遥测帧、无感闭环换相时序。

## 文档与记录
- `firmware/DirectApp/README.md` 是板级事实与阻塞项（B1–B5）的唯一权威记录；行为/结论变化时改对应章节，不要新建并行文档。
- `VALIDATION_CHECKLIST.md` 每个勾选项要附证据；`BENCHRUN.md` 是台架模式手册（上电顺序、10%/20% 限幅、EEPROM 版本）。
- 实测记录按 `firmware/DirectApp/bench/YYYY-MM-DD-主题/README.md` 存 raw CSV/PNG/`summary.json`，并写明镜像 commit 与探头位置。
- 变体实测、勘误和假阴性追加到 `bench-variants/README.md`，不要覆盖旧结论（该文件记录了非单调占空比结论）。

## 烧录前提
- STC-ISP：IRC 频率 40 MHz（固件用 `CHIPID18/24` 自行校准 HIRC，`targets.h` 对 `CPU_FREQUENCY_MHZ != 40` 有 `#error`）。
- EEPROM 区必须覆盖 `0xFFF800–0xFFFFFF`（2K），否则 IAP 被拒、台架蜂鸣不响；镜像不得侵入该保留区。
