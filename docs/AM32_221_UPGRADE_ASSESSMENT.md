# AM32 2.21 升级评估

结论先行：**本工程保持在 AM32 2.18 算法基线，不升级到 2.21。**
2.21 原版已作为只读参照放在 `firmware/AM32Core/upstream/`，
`tools/am32_provenance.py` 逐字节保护它。

本文记录这个决定依据的逐函数对比，供将来重新评估时不必重做。

## 1. 背景

本工程是 AM32 的**裁剪定制版**，不是通用移植：

| 项目 | AM32 v2.18 原版 | 本工程 |
|---|---|---|
| `Src/main.c` | 2196 行 | **1073 行**（`dshot`/`signal` 合并进来） |
| `Inc/targets.h` | 多 MCU 目标表 | **268 行，单目标 `AI8051U_DIRECT_APP`** |
| `Src/dshot.c` / `Src/signal.c` | 286 / 262 行 | **已删除** |
| `Src/servo.c` / `Src/ushot.c` | 不存在 | **新增** 141 / 194 行 |
| AM32 核心算法函数 | 在 `main.c` | **在 `Mcu/8051u/Src/commutate.c`** |

最后一行是关键：本工程把 `commutate`、`interruptRoutine`、`PeriodElapsedCallback`、
`zcfoundroutine`、`getBemfState`、`advanceincrement`、`startMotor`、`changeCompInput`
八个 AM32 核心函数**从 `main.c` 移到了硬件层**。`main.c` 只剩 `main()` 和 `tenKhzRoutine()`。

2.21 的 `main.c` 把这八个函数放在原位。所以升级不是替换文件，而是结构重组。

## 2. 逐函数对比：2.18 vs 2.21

对上述八个核心函数逐个对比 `Src/main.c` 中 2.18 与 2.21 的实现。

| 函数 | 差异内容 | 判定 |
|---|---|---|
| `commutate` | `#ifdef INVERTED_EXTI`（STM32 专属）；`RPM_PULSE_PORT` 引脚输出（STM32 专属）；`average_interval > polling_mode_changeover + 500` vs 硬编码 `2500` | **等价** |
| `interruptRoutine` | **2.21 把卡死保护整段注释掉了** | **退化** |
| `PeriodElapsedCallback` | 提前角公式 `(ci >> 3) * temp` vs `(ci * temp) >> 6` | **已实测无改善** |
| `zcfoundroutine` | 同上公式差异；删除一段已注释的代码；增加 `#ifdef NXP` 的 `COM_TIMER->MR[0]` | **无可移植改进** |
| `getBemfState` | 只差一行注释 | **等价** |
| `advanceincrement` | 完全相同 | **等价** |
| `startMotor` | 完全相同 | **等价** |
| `changeCompInput` | 平台实现不同（`PIE`/`NIE` 与 `P4IM0` 两套），语义等价 | **等价** |

### 2.1 `commutate` 的阈值差异实为等价

2.18 硬编码：

```c
if (average_interval > 2500) { old_routine = 1; }
```

2.21 改为可配置：

```c
polling_mode_changeover = POLLING_MODE_THRESHOLD;   /* 非双向时 */
if (average_interval > polling_mode_changeover + 500) { ... }
```

2.21 默认 `POLLING_MODE_THRESHOLD = 2000`（`Inc/targets.h`），
故条件为 `average_interval > 2500`，**与 2.18 完全一致**。

### 2.2 `interruptRoutine` 的差异是删除保护

2.18 有：

```c
if (average_interval > 125) {
    if ((INTERVAL_TIMER_COUNT < 125) && (duty_cycle < 600) && (zero_crosses < 500)) {
        return;                       /* 应不可能：失步？直接退出 */
    }
    stuckcounter++;                   /* 主循环再次运行前卡在 100 次中断 */
    if (stuckcounter > 100) {
        maskPhaseInterrupts();
        zero_crosses = 0;
        return;
    }
}
```

2.21 把这段**整段注释掉**。移植它等于删掉卡死保护。

### 2.3 提前角公式已由台架实验证伪

| | 公式 | `temp_advance` 来源 | 实际提前角 |
|---|---|---|---|
| 2.18（本工程） | `(ci >> 3) * temp` | 源码常量 2（`eeprom.c` 强制钳位） | **25.0%**（15.0°） |
| 2.21 | `(ci * temp) >> 6` | `advance_level - 10`，设置页字段 | 视配置 |

同一 `temp_advance` 下，2.18 的提前角是 2.21 的 **8 倍**。

**但这一点已经台架验证过没有价值**：在 AM32 2.21 移植工程上把提前角从 5.6° 提高到
15.0°（与 2.18 相同运行点，`advance_level` 16 → 26），闭环换相间隔抖动**无改善**。
该实验的完整记录见 `DIRECTAPP_PORT_LESSONS.md` 第 3 节。

**结论：2.18 → 2.21 在这八个核心函数上，没有任何一处是本平台需要的算法改进。**
三项是平台专属代码，一项已实测无改善，一项是删除保护，三项等价。

## 3. 为什么不采用「替换 main.c」的方式

2.21 的 `upstream/Src/main.c` 是通用上游代码，**假定平台层自行处理电机使能与安全**。

而本工程的 `main()` 内嵌 **29 处 `directApp*` 调用，涉 14 个符号**（`grep -c directApp firmware/Src/main.c`）：

```
directAppBenchDiagStage             ×8    诊断分阶段标记
directAppSafeOutputs                ×3    强制安全输出
directAppMotorEnablePermitted       ×3    电机使能判定
directAppSafeIdleLoop               ×2    安全空闲循环
directAppInit                       ×2    初始化安全门禁
directAppBenchTick                  ×2    20 kHz 台架油门/armed 保持
directAppEnableDriver               ×1    DRV8320H 唤醒
directAppEnableComparatorZeroCross  ×1    过零比较器使能
directAppBenchReportResetCause      ×1
directAppBenchEnsureSettings        ×1
directAppBenchReleasePwm            ×1    驱动唤醒后才放行 PWM
directAppBenchInit                  ×1
directAppBenchDiagInit              ×1
directAppBenchDiagPoll              ×1
```

（早先这里记作「27 处」，是漏了 `directAppBenchTick` 与 `directAppBenchDiagPoll`
两处，且 `directAppMotorEnablePermitted` 记成 ×2；以 `grep` 结果为准。）

直接替换 `main.c` 会**丢失整个安全链**：上电即可能驱动电机、复位/故障路径不再强制关断、
DRV8320H 唤醒时序丢失、PWM 可能在驱动未唤醒时输出。

要保留安全链，必须在 2.21 原版 `main.c` 里插入钩子调用点——
那就失去了逐字节一致性，变成维护一份 2.21 补丁版本，且必须重新验证整个安全链。
**这是重做工程级别的工作，不是升级。**

## 4. 本工程已为 2.21 做的准备（阶段 C）

即使不升级，Mcu 层契约已就绪，将来若决定接入 2.21 的 `main.c` 不必从零开始：

### 4.1 `firmware/Mcu/8051u/Src/am32_221_contract.c`

提供 2.21 `main.c` 期望平台层提供的符号，每个都带完整语义注释：

| 符号 | 实现 | 关键判断 |
|---|---|---|
| `temp_comp_pwm` | 全局变量 | 2.21 有 5 处运行时写入点，`phaseouts.c` 九处消费。本工程原本直接读 `eepromBuffer.eeppack.comp_pwm`，现改为读一次播种的副本，值与时序不变 |
| `initAfterJump()` | **空实现** | 2.21 的 f051 版本是向量表复制 + SYSCFG 时钟 + SRAM 重映射 + SysTick，全是 Cortex-M0 专属，AI8051U 上无对应物 |
| `enableCorePeripherals()` | **空实现** | 若在此设 `PWMA_ENO`/`BKR`/`CR1`，会绕过 Direct App 安全门禁、在驱动唤醒前通电 |
| `setIndividualRGBLed()` | 空实现 | 板上无 RGB LED，`USE_RGB_LED` 未定义，无代码路径调用 |
| `getSmoothedCurrent()` | **故意不定义** | 2.21 的 `main.c:820` 自带，重复定义会导致链接失败 |

### 4.2 EEPROM 布局对齐

2.21 用 `EEPROM_VERSION 4`，与 2.18 的差异**只在字节 5-16**：
2.18 是 `char firmware_name[12]`，2.21 是 9 个功能字段 + 3 字节保留。

字节 0-4 与 17-191 **两边完全一致**。

本工程用命名 union 保留双视图（C251 是 C90，拒绝匿名 union，实测报 `ERROR C25`）：

```c
union {
    struct { char firmware_name[12]; };        /* 2.18 视图，bench_run.c 使用 */
    struct { uint8_t max_ramp; ... } v4;       /* 2.21 视图 */
}
```

`EEPROM_VERSION` 已改为 4。

**未修复的后果（有意保留）**：改版本号本身不做迁移。一个非空的 2.18 sector
会被按 2.21 含义解读，且本工程不会自动重写它。

### 4.3 provenance 基线

`firmware/AM32Core/upstream/` 是 AM32 2.21 逐字节原版（35 文件，
commit `a47e94c20c19e3b399b131d87499d2bc53b6ce3c`），由
`tools/am32_provenance.py --check` 用显式白名单校验。

`firmware/Mcu/8051u/` 是本地硬件层，**不在逐字节保护范围内**
（见 `AM32_CHANGELOG.md`）。

## 5. 将来若真要升级，唯一有价值的路径

1. 把 2.21 的 `upstream/Src/main.c` 整个接入，替换现有 `main.c`
2. 把 `Mcu/8051u/Src/commutate.c` 里的八个核心函数移出（2.21 的 `main.c` 已包含）
3. `Mcu/8051u/` 只保留纯硬件层：`phaseouts`、`peripherals`、`adc`、`eeprom`、`input`、`mcu`、`uart`
4. 把 29 处 `directApp*` 安全逻辑改造成 2.21 `main.c` 可调用的钩子
5. **重新验证整个安全链**（这一步无法省略，且必须台架）

第 4 步会破坏 2.21 的逐字节一致性，需要在 `AM32_CHANGELOG.md` 记录这份补丁的每一处改动。

## 6. 未验证事项

- `am32_221_contract.c` 里 `temp_comp_pwm` 未加 `volatile`，依据是静态读调用图
  （本工程只有 `loadEEpromSettings()` 在 20 kHz 循环使能前写入）。**未重新测量 PWM 波形。**
- EEPROM 字节 5-16 的字段偏移是手工从 `upstream/Inc/eeprom.h` 转录的，
  **未对真实 AM32 2.21 设置页验证**。
- `enableCorePeripherals()` 是否应完全空实现，取决于 2.21 `main.c` 是否依赖它的
  其它副作用（f051 版本在 `USE_LED_STRIP`/`USE_RGB_LED` 下还调用 LED 初始化，
  本目标未定义这两个宏）。**接入 2.21 时必须重新核对。**
