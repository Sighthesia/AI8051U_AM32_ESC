# AI8051U / STC32 直启 AM32 电调（Keil C251）

## 仓库结构
- `firmware/` — 固件源码（`Src/`、`Inc/`、`Mcu/8051u/`）。板级引脚/通道的**唯一入口**是 `firmware/Inc/targets.h`。
- `firmware/DirectApp/` — 唯一 Keil 工程 `AI8051U_DirectApp.uvproj`、板级文档、静态校验脚本、台架记录。
- `ref/` — 只读上游参考（约 926 MB：AM32、Icey7122 移植、SeekFree 例程、网表）。**禁止修改、暂存或提交**（`.gitignore` 已忽略）。
- `.specs/2026-10-18-ai8051u-am32-direct-app-migration.md` — 验收契约 AC-01..AC-11，动代码/文档前先对照。
- `.agents/skills/siglent-sds800xhd-control/` — 台架示波器（Siglent SDS824X HD，TCP 5025）操作技能。
- `firmware/AM32Core/upstream/` — AM32 **2.21 逐字节原版**（只读参照，不参与构建），由 `tools/am32_provenance.py --check` 校验。
- `docs/AM32_221_UPGRADE_ASSESSMENT.md` — **为什么本工程停在 2.18 而不升级 2.21** 的逐函数对比与结论。动 AM32 相关代码前先读。
- `docs/DIRECTAPP_PORT_LESSONS.md` — 姊妹工程 DirectAPP 的移植经验（栅极判定方法、延时回绕、闭环抖动 11 项排除记录、安全链设计教训）。
- `docs/DIRECTAPP_ADAPTER_ARCHITECTURE.md` — DirectAPP `AM32Port/` 适配层的结构记录（5294 行，10 个模块）。含可直接复用的契约：两个安全输出函数的分离、驱动使能握手、`CEN` 永不清除的不变式、六步角色表、P4.1 诊断通道互斥设计。**若将来要重做适配层，先读这份。**
- `docs/AM32_CHANGELOG.md` — AM32 来源、commit、许可证与本地硬件层边界。
- `tools/mcu_symbol_audit.py` — 比对 AM32 上游 `main.c` 期望的符号与 `Mcu/8051u/` 实际导出（`--check` 有缺口时退出码 1）。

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

#### 2026-11-02 — 阶段 B2 评估：8 个核心函数无可移植的算法改进，方案不执行

阶段 C 完成后评估 B2（把 2.18 的 8 个核心函数实现替换为 2.21 版本，
保留参考工程 `main()` 与安全链）。逐函数对比 2.18 与 2.21 的实际差异：

| 函数 | 差异 | 判定 |
|---|---|---|
| `commutate` | `INVERTED_EXTI` 宏、`RPM_PULSE_PORT` 引脚（均 STM32 专属）；`polling_mode_changeover + 500` vs 硬编码 2500 | **等价**：2.21 默认 `POLLING_MODE_THRESHOLD=2000`，故条件同为 `> 2500` |
| `interruptRoutine` | **2.21 把卡死保护整段注释掉了**（`average_interval > 125` 的 stuckcounter 逻辑） | **退化**：移植等于删掉保护 |
| `PeriodElapsedCallback` | 提前角公式 `(ci>>3)*temp` vs `(ci*temp)>>6` | **已实测无改善**（2026-11-02 台架） |
| `zcfoundroutine` | 同上公式差异 + 删死代码 + `#ifdef NXP` 分支 | **无可移植改进** |
| `getBemfState` | 只差一行注释 | **等价** |
| `advanceincrement` | 完全相同 | **等价** |
| `startMotor` | 完全相同 | **等价** |
| `changeCompInput` | 平台实现不同（已在七点对照中核实语义等价） | **等价** |

**结论：2.18 → 2.21 在这 8 个核心函数上，没有任何一处是 AI8051U 需要的算法改进。**

执行 B2 只会：引入已实测无改善的提前角公式、删掉卡死保护、失去参考工程已验证可用的代码。
**因此不执行 B2。**

### 阶段 B 的真正障碍（记录，供将来决策）

参考工程 `main()` 内嵌 **27 处 `directApp*` 安全逻辑**：

```
directAppInit                ×2   directAppMotorEnablePermitted ×2
directAppSafeOutputs          ×3   directAppSafeIdleLoop         ×2
directAppEnableDriver         ×1   directAppBenchReleasePwm      ×1
directAppBenchEnsureSettings  ×1   directAppBenchDiagStage      ×8
... 共 27 处
```

2.21 的 `upstream/Src/main.c` 完全没有这些。直接替换会**丢失整个安全链**
（电机使能门禁、故障强制关断、DRV8320H 唤醒时序、PWM 放行时机）。

将来若要做真正的 2.21 接入（方案 B1），必须：
1. 把这 27 处改造成 2.21 `main.c` 可调用的钩子
2. 但 2.21 原版里**没有这些钩子的调用点**，仍需修改 2.21 的 `main.c`，
   从而失去逐字节一致性
3. 或维护一份 2.21 的补丁版本
4. 且必须重新验证整个安全链

**这是重做工程级别的工作，不是升级。**

### 阶段 C 的成果（保留，有效）

- `firmware/Mcu/8051u/Src/am32_221_contract.c`：2.21 契约符号就绪
- EEPROM 布局对齐 2.21（字节 5-16 命名 union 双视图），`EEPROM_VERSION 4`
- `firmware/AM32Core/upstream/`：2.21 逐字节原版，`tools/am32_provenance.py` 保护
- `docs/AM32_CHANGELOG.md`：来源与许可记录
- 8 个 bench 变体全部构建通过（0 Error）

**2.21 原版已在仓库内，随时可用于对照或将来接入。**
