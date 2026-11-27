# 接入 AM32 2.21 的安全链钩子设计

> 状态：**设计稿，未实现**。先定方案再改代码，因为方案定错后面全部白做。
>
> 分支：`am32-221-upgrade`（从 `5696f4f` 起）。`main` 保持 `5696f4f` 不动。

## 1. 这个设计要解决的问题

2.21 的 `upstream/Src/main.c`（2428 行）是通用上游代码，**假定平台层自行处理
电机使能与安全**。本工程的安全链内嵌在 `firmware/Src/main.c` 里，共 14 处调用、
29 个 `directApp*` 符号。

直接替换 `main.c` 会丢失整条安全链：上电即可能驱动电机、故障路径不再强制关断、
DRV8320H 唤醒时序丢失、PWM 可能在驱动未唤醒时输出。

所以要在 2.21 的 `main.c` 里插入钩子调用点。**这会破坏逐字节一致性**，
必须在 `docs/AM32_CHANGELOG.md` 记录每一处改动。

## 2. 两边的结构差异（实测，非推测）

| 差异 | 2.21 upstream | 本工程 |
|---|---|---|
| EEPROM 访问 | `eepromBuffer.xxx`（扁平）| `eepromBuffer.eeppack.xxx`（嵌套）|
| 定时器 | `tim1_arr` / `TIMER1_MAX_ARR` | `pwm_arr` / `PWM_MAX_ARR` |
| 设备探测 | `checkDeviceInfo()` | 无（直启，无 bootloader）|
| `main()` 返回类型 | `int main(void)` | `void main(void)` |
| 平台初始化 | `initAfterJump()` + `enableCorePeripherals()` | 同名符号在 `am32_221_contract.c`，空实现 |
| 安全链 | **无** | 14 处 `directApp*` 调用 |

前四项是机械改名，可以用 `#define` 或直接改写解决，**不涉及语义**。
第五项是必须新增的。

## 3. 钩子清单：六个插入点

把现有 14 处调用归纳为 6 个语义钩子。钩子放在 `firmware/Src/direct_app_hooks.c`，
`main.c` 只调钩子，不直接调 `directApp*`——这样 `main.c` 与上游的 diff 最小，
且钩子本身可以独立测试。

### H1 `directAppHookPreInit()` —— 第一件事

**位置**：`main()` 第一行，任何外设配置之前。

**语义**：把「不驱动桥」的 GPIO 状态先建立起来，再让任何代码碰栅极驱动引脚。

**现有实现**：`directAppInit()`（`main.c:346`）。

**为什么必须在最前**：`initCorePeripherals()` 会配置 PWMA，如果此时 ENO/BKR
不是安全值，MOSFET 可能瞬间导通。

---

### H2 `directAppHookPostSettings()` —— 设置加载之后，电机路径之前

**位置**：`loadEEpromSettings()` 之后，`forward`/`pwm_arr` 配置之前。

**语义**：强制置为 disarmed，然后判定电机路径是否放行。**不放行就不返回。**

**现有实现**：`main.c:388-411` 的整段，包含：

```c
armed = 0; inputSet = 0; newinput = 0; adjusted_input = 0;
EDT_ARMED = 0; EDT_ARM_ENABLE = 0;

#if !DIRECT_APP_B3_INPUT_CLOSED
    directAppSafeOutputs();
    directAppSafeIdleLoop();        /* 不返回 */
#endif

if (!directAppMotorEnablePermitted()) {
    directAppSafeOutputs();
    directAppSafeIdleLoop();        /* 不返回 */
}
```

**关键**：这个钩子在闸门打开时**返回**，闸门关闭时**死循环**。
返回值语义必须显式，不能让 2.21 的 `main.c` 误以为可以继续。

---

### H3 `directAppHookEnableZeroCross()` —— 放行之后

**位置**：H2 返回之后立即。

**语义**：使能过零比较器（B1 关闭时才有意义）。

**现有实现**：`directAppEnableComparatorZeroCross()`（`main.c:419`），
包在 `#if DIRECT_APP_B1_COMPARATOR_CLOSED` 里。

---

### H4 `directAppHookEnableDriver()` —— 驱动唤醒

**位置**：原 `#ifdef STC` 块的位置（`main.c:464`），即启动音之前。

**语义**：把 DRV8320H 从 shutdown 拉起来。受安全闸门限速：
闸门开着或 nFAULT 有效时**什么都不做**，改为重申安全状态。

**现有实现**：`directAppEnableDriver()`。

**顺序要求**：必须在 `directAppBenchReleasePwm()` 之前——驱动没醒时放行 PWM
等于对着未使能的栅极驱动发脉冲。

---

### H5 `directAppHookReleasePwm()` —— 驱动醒了之后

**位置**：紧跟 H4。

**语义**：把栅极引脚交还给 PWMA（默认 `ENO=0`、`MOE=0`、计数器停止）。

**现有实现**：`directAppBenchReleasePwm()`，仅 `DIRECT_APP_BENCH_RUN` 下存在。

**为什么单独成钩子**：不交还 PWM，启动音是哑的，电机路径永远不换相。

---

### H6 `directAppHookMainLoopTick()` —— 20 kHz 循环

**位置**：`tenKhzRoutine()` 或 2.21 的等价位置，每个 20 kHz 周期。

**语义**：台架模式下维持油门与 armed 状态；生产模式下只做安全监视。

**现有实现**：`directAppBenchTick()`（`main.c:116`，在 `tenKhzRoutine()` 里）。

**这是热路径**。`directAppBenchTick` 的大小与转速直接相关（见 §6）。

## 4. 被排除的调用点

现有 14 处里有 8 处**不进钩子**，因为它们只服务于台架变体，而接 2.21 时
台架功能另议：

| 调用 | 处理 |
|---|---|
| `directAppBenchDiagStage` ×8 | 不接（诊断通道已决定不恢复）|
| `directAppBenchEnsureSettings` | 移到 `direct_app_hooks.c`，由 H2 内部调用 |
| `directAppBenchInit` | 同上 |
| `directAppB1ProbeLoop` | 不接（B1 已关闭，探测循环不再需要）|
| `directAppSafeIdleLoop` ×2 | 被 H2 内部吸收 |
| `directAppSafeOutputs` ×3 | 被 H1/H2 内部吸收 |

## 5. 机械改名的处理方式

2.21 的 `main.c` 用扁平 `eepromBuffer`，本工程用嵌套 `eepromBuffer.eeppack`。

**不要**用 `#define eepromBuffer.eeppack` 之类的宏去骗——那会让两边都不可读。

**正确做法**：在接入时直接改写 `main.c` 里的 42 处赋值和 40 处读取为嵌套形式。
这是纯机械替换，可用 `sed` 完成，但**必须逐处核对**，因为有些地方是
`eepromBuffer.xxx` 而有些是 `eepromBuffer.version.major`（后者在 2.21 里
也是扁平的，本工程是 `eeppack.version.major`）。

同理 `tim1_arr` → `pwm_arr`、`TIMER1_MAX_ARR` → `PWM_MAX_ARR`。

## 6. 风险：热路径大小与转速

`directAppBenchTick` 的历史大小与实测结果（这是本工程最贵的教训）：

| 版本 | 大小 | 实测 |
|---|---|---|
| `5696f4f` | 215 字节 | ✅ 全速 |
| `739742b` | 255 字节 | ✅ 全速 |
| `f235a1d` | 399 字节 | ❌ 不能转 |
| 修复后（仍 265） | 265 字节 | ❌ 仍低速 |

**结论：热路径膨胀会拖慢换相，且原因未明。** 所以：

- H6 的实现必须**先测量大小**，与 `5696f4f` 的 215 字节对照
- 接入 2.21 后**第一件事是台架测转速**，不是继续加功能
- 一旦变慢，**不要猜**，按 `AGENTS.md`「排查方法论」用 `.map` 做函数级对比

## 6.1 硬约束：相函数不得读 `temp_comp_pwm`（2026-11-06 台架实测）

**接入 2.21 前必须先解决这一条，它不是可以事后发现的细节。**

实测：`ss15hold221` 的九个相函数读 `temp_comp_pwm` 时**转速减半**，
只把这九处改回读 `eepromBuffer.eeppack.comp_pwm` 就恢复全速。
两个镜像只差 9 个字节（每个相函数 1 个立即数），
**指令序列相同、`.lst` 周期计数也相同**，去掉 `volatile` 后 hex 逐字节不变。
所以这不是限定符问题，也不是能用阅读汇编发现的问题。

而 AM32 2.21 的原生写法正是这个：

```c
/* upstream/Mcu/f051/Src/phaseouts.c，九处全部如此 */
if (!temp_comp_pwm) { ... }
```

且 2.21 的 `main.c` 会在运行时改写 `temp_comp_pwm`（brake-on-zero-throttle
模式 1/2、rc_car_reverse、throttle 回到死区、back-EMF 超时），所以不能简单地
「删掉这个变量、直接读设置」——那样会丢掉运行时覆盖的能力。

接入时二选一：

| 方案 | 做法 | 代价 |
|---|---|---|
| **A. 宏** | `#define temp_comp_pwm (eepromBuffer.eeppack.comp_pwm)`，2.21 的写入点直接改设置 | 改设置会影响持久化语义，需确认 2.21 不会误存 |
| **B. 只读副本** | 保留 `temp_comp_pwm` 供 2.21 改写，但相函数读设置；在 2.21 每个写入点同步回设置 | 两处写、容易漏，需要静态检查 |

**推荐 A**：2.21 的这些覆盖都是运行时的临时行为，本工程的 EEPROM 保存路径
独立于这些赋值，用宏最不容易漏。

**这条必须在第 6 步（接入 `main.c`）之前决定，并写成静态检查。**

## 6.2 实测状态：混合分工，八个核心函数留在原版（2026-11-07）

接入推进到「能跑且正常」的实际分工：

| 部分 | 来源 | 说明 |
|---|---|---|
| `main()` | **2.21** | 初始化顺序 + 六个钩子 |
| `tenKhzRoutine()` | **2.21** | 20 kHz 循环 |
| `getSmoothedCurrent()` | **2.21** | 电流平滑 |
| `doPidCalculations()` | 本工程 `functions.c` | 两版等价，链接器取了本工程的 |
| **八个核心换相函数** | **原版 `commutate.c`** | `commutate` / `interruptRoutine` / `PeriodElapsedCallback` / `zcfoundroutine` / `getBemfState` / `advanceincrement` / `startMotor` / `changeCompInput` |

### 为什么八个函数留在原版

试过让 `commutate()` 用 2.21 版本，其余七个保持原版——**立刻出问题**：转速低、电流
从 1.1 A 涨到 4 A、力矩抖动。

原因是两套 `step` 约定：2.21 的 `commutate()` 维护 `step` 1..6 并调用
`comStep(step)`（内部 `step-1`），而原版的 `PeriodElapsedCallback` /
`zcfoundroutine` / `getBemfState` 都按 `step` 0..5 理解。**同一个 `step` 值在两边
差一个相，换相时刻整体偏移。**

`commutate.c` 里 `commutation_intervals[step]`（原版）与
`commutation_intervals[step-1]`（2.21）也是这个差异的一部分。

**规则：八个核心函数必须整体切换，不能只切一个。** 每次切必须台架验证转速与电流。

### 已验证的可用镜像

| 镜像 | code | 内容 | 实测 |
|---|---|---|---|
| `e7177caf` | 15685 | 八个核心函数回原版、诊断代码清除 | 正常转速、正常电流 1.1 A |
| **`32fd11ed`** | **15700** | **+ `SET_TEMP_COMP_PWM` 宏（§6.1 硬约束解法）** | **与上者一致** |

`SET_TEMP_COMP_PWM(v)` 同时写 `temp_comp_pwm` 与 `eeppack.comp_pwm`，让 2.21 的运行时
覆盖能到达相函数，而相函数不必读那个会掉速的独立变量。6 个写入点全部改用它，
`C-09` 静态检查守着「相函数只读设置」这条规则（负向验证过）。

## 7. 分步实施顺序

每步都要构建 + 台架验证转速，不能攒到最后一起验。

| 步 | 内容 | 验证 |
|---|---|---|
| 1 | 取回 `upstream/` 35 文件 + provenance 基线 | `am32_provenance.py --check` PASS |
| 2 | `am32_221_contract.c` 加进 `uvproj` | 构建 0 error，code 增量 < 100 字节 |
| 3 | EEPROM v4 双视图 | 构建通过，`verify_direct_app.py` 0 failure |
| 4 | 写 `direct_app_hooks.c`（6 个钩子），**先不动 `main.c`** | 构建通过，行为不变（钩子未被调用）|
| 5 | 把现有 `main.c` 的 14 处调用改成 6 个钩子调用 | **台架测转速，必须仍全速** |
| 6 | 接入 2.21 `main.c`，机械改名 + 插入 6 个钩子 | 构建通过 |
| 7 | 台架验证安全链与转速 | 逐项 |

**第 5 步是关键检查点**：如果改成钩子后转速掉了，说明钩子抽象本身有开销，
必须在接 2.21 之前解决，否则会把问题混进更大的改动里。

## 8. 台架验证清单（第 7 步）

| 项 | 判据 |
|---|---|
| 上电不驱动电机 | `DirectApp` 镜像上电后电桥无输出 |
| 闸门关闭时死循环 | B2–B5 任一打开时不换相 |
| nFAULT 强制关断 | 拉低 nFAULT 后 PWM 立即停止 |
| DRV8320H 唤醒时序 | 逻辑分析仪：EN 上升先于第一个 PWM 边沿 |
| PWM 不在驱动前输出 | 同上 |
| 转速 | 与 `9a8aa233` 对照，不得明显低于 |
| 热路径大小 | H6 对应函数 ≤ 255 字节 |

## 9. 未解决的前提

- **`enableCorePeripherals()` 空实现是否够**：文档 §6 已标注未验证。
  接入时必须核对 2.21 `main.c` 是否依赖它的其它副作用。
- **EEPROM 字节 5-16 字段偏移**：手工转录，未对真实 2.21 设置页验证。
- **`temp_comp_pwm` 未加 `volatile`**：依据是静态读调用图，未重新测 PWM 波形。

## 10. 这份设计没有回答的问题

- 接入 2.21 后，台架变体（`ss15hold` 等）怎么办？是重建还是放弃？
- `ss15hold` 的 defines 是台架专用，接 2.21 后还能否复现 `9a8aa233`？
  **答案很可能是不能**——所以 `main` 分支必须保留。
- 如果 2.21 接入后转速上不去，回退路径是什么？

这三个问题需要在动代码前明确。
