# AM32 2.21 移植到 AI8051U —— 进度总结（2026-11-07）

## 一、结论先说

**2.21 已全部接入，台架实测正常。** 八个核心换相函数、`main()`、`tenKhzRoutine()`
都来自 AM32 2.21 的 `main.c`，转速与电流与 2.18 基线一致。

| 项 | 值 |
|---|---|
| 分支 | `am32-221-upgrade` |
| 已验证镜像 | **`ss15hold221` = `b0556a3f`**，code 15647 |
| 实测 | 正常转速、正常电流（1.1 A）|
| 静态检查 | 189 checks / 0 failure / 9 warning |
| 基线 `ss15hold`（main 分支） | `9a8aa233` 完好未动 |

**但这不是「升级」**：`docs/AM32_221_UPGRADE_ASSESSMENT.md` §2 的逐函数对比结论仍然
成立——2.21 在核心算法上没有本平台需要的改进。这次工作的价值在**结构**：
`main.c` 现在可逐行对照上游，将来跟进 AM32 新版本的成本降低了。

## 二、做了什么

### 2.1 阶段划分

| 阶段 | 内容 | 状态 |
|---|---|---|
| 0 | 基线确认：`ss15hold` = `9a8aa233` 全速，可复现 | ✅ |
| 1 | 安全链抽成六个钩子（`direct_app_hooks.c`），先不接线 | ✅ `9c2db1d` |
| 2 | `main.c` 改用钩子，台架验证全速 | ✅ `66db8e6` |
| 3 | 2.21 契约符号编译进工程（+3 字节）| ✅ `dc3fa62` |
| 4 | EEPROM 双视图（字节 5-16 的 2.18/2.21 兼容）| ✅ `3f761de` |
| 5 | 2.21 `main.c` 适配到本工程数据模型，0 error | ✅ `eee8694` |
| 6 | 链接进固件，六个钩子接入 | ✅ `7f60923` |
| 7 | 八个核心函数整体切到 2.21 | ✅ `717d154` |

### 2.2 关键技术决定

**（1）不做适配层，只做钩子**

原计划是把安全链抽成独立的 `AM32Port/` 适配层（姊妹工程 `DirectApp` 的做法）。
分析后放弃：本工程的安全逻辑内嵌在 `main()` 里，共 14 处调用、29 个 `directApp*`
符号，抽出来要么破坏上游一致性，要么只是把问题从 `main.c` 搬到另一个文件。

改成六个语义钩子（H1..H6），`main.c` 的 diff 最小，且钩子本身可独立测试。
详见 `docs/AM32_221_HOOK_DESIGN.md`。

**（2）`upstream/` 保持逐字节原版，但它不参与构建**

`firmware/AM32Core/upstream/` 是 2.21 的**参照物**，不是构建输入——35 个文件一个
都不在 `uvproj` 里。它只服务于 `am32_provenance.py --check`。

本工程的全部改动在 `firmware/Src/main.c`，用三种注释前缀标记
（`[compat]` 105 处、`[bisect]` 24 处、`[Direct App]` 15 处），可以用
`grep -n "/\* \[\(Direct App\|compat\|bisect\)" firmware/Src/main.c` 列出。

**曾经有一份 `compat/main_221_adapted.c`（手工同步的副本），已删除**——它在
试错过程中落后真实文件 300 行。`C-08` 现在会在它重新出现时 FAIL（负向验证过）。

**「上游文件原样参与构建」在 AI8051U 上不可能**：C251 是 C90，编译不了 2.21 的
15 处设计化初始化器、`_Static_assert`、5 处 `for (int i = ...)`。这是编译器代差，
不是适配缺陷。

所以目标是让升级**可执行**，不是让上游文件参与构建。工具：
`tools/am32_upgrade_diff.py` 对比两个上游版本，输出「上游改了、本工程也改过」的
函数清单——那是换版本时唯一需要人工审查的部分。其余可直接取上游或保留本工程版本。

差异会自动分类为 `mechanical only`（可脚本重放）和 `N marker(s)`（设计改动）。

**（3）相函数读设置，不读独立变量**

`temp_comp_pwm` 是 2.21 的运行时状态变量，但相函数读它会使转速减半（详见
`docs/AM32_221_PORTING_PITFALLS.md` §四）。解法：相函数读
`eepromBuffer.eeppack.comp_pwm`，2.21 的写入点通过 `SET_TEMP_COMP_PWM()` 宏同步。
`C-09` 守着这条规则。

**（4）八个核心函数必须整体切换**

两套 `step` 约定（2.21 用 1..6、原版用 0..5）不能共存。只切一个会导致换相时刻
偏移一相，实测 4 A / 剧烈抖动。用 `.map` 文件的 `?PR?X?_?MAIN` vs `?_?COMMUTATE`
可以一眼看出谁是谁。

## 三、踩到的坑

完整记录在 **`docs/AM32_221_PORTING_PITFALLS.md`**，按「下次会不会再踩」排序：

1. **赋值在一个被屏蔽的函数里**（三个 bug 同一形状：`temp_advance`、
   `polling_mode_changeover`，以及将来可能还有别的）
2. **同一行代码在两版里含义相反**（`rising = step % 2`）
3. **混用两套约定**（八个函数必须整体切换）
4. **相函数不能读独立变量**（机理未查明）
5. 构建环境：`Objects/` 必须清、探针要 `MODEL(XSMALL)`、C251 是 C90
6. **隐式声明会让参数传错**（缺头文件时 `comStep(char)` 收到 0）
7. **不要执行破坏性验证**（两次真把基线覆盖了）
8. **单次观测不是结论**（曾经据此写错结论并提交）

## 四、无解的问题

### 4.1 EDATA 变量读取导致转速异常（提交论坛）

**现象**：同一份源码，九个相函数读独立 `volatile uint8_t` 全局变量时转速减半，
改读结构体字段就正常。两个 hex 只差 9 个字节，指令序列与周期计数完全相同，
`volatile` 无影响。

**已排除**：代码大小、热路径膨胀、`volatile`、`.lst` 可见的周期差异、编译选项。

**已做但未定论的实验**：四个变体测 EDATA 布局与转速的关系，结果**非单调**
（`?STACK` 在 `0x280` 快、`0x281` 快、`0x282` 慢，但 `0x282` 换布局又变快），
且**关键那次复测推翻了首次结论**。所以「地址决定转速」不成立。

**提问文案**：`docs/STC_FORUM_QUESTION_EDATA_SPEED.md`（可直接发到 STC 论坛）。

**当前绕行**：相函数读设置字段 + `SET_TEMP_COMP_PWM()` 宏同步。这是规避，不是解决。

### 4.2 断电瞬间的力矩变化（未查证）

断电后母线电压缓慢下降、转子仍在转时，有一瞬间的力矩变化。可能正常（BEMF 随电压
下降而比例变化，控制器仍在换相；2.21 有 back-EMF timeout 逻辑处理这个场景）。
**未验证，不声称已解决。**

### 4.3 `advanceincrement()` 的 `!forward` —— 已修并验证

2.21 上游判 `!forward`，与它自己的 `commutate()`（`forward=1 → step++`）和
`phase_A_position = (step-1)*60` 矛盾，正弦启动的相位斜坡因此反向。

**已改为 `forward`**，并用专门的 `ss_sine` 变体（`use_sine_start=1` +
`throttle=100`，落在正弦步进的 `48..137` 区间）台架验证：
**启动平滑、电流 0.17 A、转动较平稳**。

普通台架变体测不出这个——`input=298` 走 `else` 分支，`phase_A_position = 0`
立刻覆盖了斜坡结果。

## 五、安全链验证

### 5.1 已完成（2026-11-07 实测）

| # | 项目 | 方法 | 结果 |
|---|---|---|---|
| 1 | **上电不驱动电机** | 烧 `directapp` = `392cb20c`（`MOTOR_ENABLE_ACK=0`，B2–B5 全开）| ✅ 不转、无蜂鸣、LED 2 Hz（`SafeIdle` 心跳）|
| 3 | **单个阻断项足以拦住电机路径** | 见 5.2 | ✅ 编译期已证 |

`directapp` 镜像之前**无法烧录**：`stcgal_flash.py` 把 `directapp` 指向
`Objects/`，那里没有 `build.txt`、不在 `manifest.json`，所以工具拒绝它。
**那个拒绝是对的**——本工程烧错镜像的代价是几天。修法是让镜像可识别，不是放宽
检查：新增 `tools/build_directapp.py`，把 `DirectApp` target 像普通变体一样归档。
它还会在 `DirectApp` 的 Define 字段非空时拒绝构建。

### 5.2 验证 3 的结论：不需要单独的镜像

本来想构建一个「`MOTOR_ENABLE_ACK=1` 但 B4 打开」的变体做负向测试。**它产出的
镜像与 `directapp` 逐字节相同**（都是 `392cb20c`），因为：

```c
uint8_t directAppMotorEnablePermitted(void) {
    if (DIRECT_APP_BLOCKERS_OPEN != 0) {   // B4 打开 -> 非零，这里就返回
        return 0;
    }
    if (!DIRECT_APP_MOTOR_ENABLE_ACK) {    // 永远不执行，编译期折叠掉
        return 0;
    }
```

**这本身就是验证 3 的答案**：阻断项检查在使能确认之前，所以任一阻断项打开时，
`MOTOR_ENABLE_ACK` 设成 0 还是 1 生成的机器码完全一样。闸门的第一层有效，
且不依赖使能确认的值。

注意这个实验**不能用 `BenchRun` target**：`bench_run.c` 有编译期约束
`#if DIRECT_APP_BLOCKERS_OPEN != 0 → #error`，那条 `#error` 是对的（台架就是要
驱动电机）。

### 5.3 nFAULT：硬件关断，固件只监控（2026-11-07 修正）

**原设计错误**：`directAppMotorEnablePermitted()` 里写了
`if (directAppFaultPinAsserted()) return 0;`，`directAppEnableDriver()` 唤醒后也
据此退回安全状态。**这等于用软件重新实现一遍硬件关断。**

DRV8320H 的 nFAULT 是硬件保护：芯片自己把栅极拉到安全状态，比软件快几个数量级。
固件再拒绝一次只会：

- 掩盖硬件是否真的生效（无法从外部区分「硬件关了」和「软件关了」）
- 在硬件恢复后仍需要软件配合才能重启，多一层耦合

**现在的分工**：

| 谁 | 做什么 |
|---|---|
| DRV8320H 硬件 | nFAULT 有效时立即关断栅极 |
| 固件 | **只监控** `direct_app_nfault_asserted`，条件恢复后重新使能 |

`AC-07` 检查跟着改了：原来断言「permitted() 拒绝 nFAULT」，现在断言
「permitted() 里不出现 `directAppFaultPinAsserted`，但状态仍被记录到
`direct_app_nfault_asserted`」。**负向验证过**：把软件拒绝加回去 → FAIL。

### 5.4 已完成（补充）

| # | 项目 | 结果 |
|---|---|---|
| 4 | **DRV8320H 唤醒时序** | ✅ 手动验证：`DRV_ENABLE` 上升先于第一个 PWM 边沿 |

### 5.5 还剩

无。安全链四项全部确认：

| # | 项目 | 方式 |
|---|---|---|
| 1 | 上电不驱动电机 | 实测 |
| 2 | nFAULT 关断 | 硬件负责，固件只监控（设计已修正）|
| 3 | 阻断项拦住电机路径 | 编译期已证 |
| 4 | 驱动唤醒时序 | 手动实测 |

## 六、回退路径

| 目标 | 做法 |
|---|---|
| 回到八个函数用原版 | `git revert 717d154` 或 checkout 该提交前的 `main.c` / `commutate.c` |
| 回到 2.18 基线 | `main` 分支的 `ss15hold` = `9a8aa233`，与本次工作完全独立 |
| 任何一步的可用镜像 | `e7177caf`（15685）、`32fd11ed`（15700）、`b0556a3f`（15647）|

## 附：文件位置

| 内容 | 路径 |
|---|---|
| 钩子设计 | `docs/AM32_221_HOOK_DESIGN.md` |
| 移植坑记录 | `docs/AM32_221_PORTING_PITFALLS.md` |
| 论坛提问文案 | `docs/STC_FORUM_QUESTION_EDATA_SPEED.md` |
| 升级评估（为什么停在 2.18 的算法层面）| `docs/AM32_221_UPGRADE_ASSESSMENT.md` |
| 适配版 `main.c` 与改动清单 | `firmware/AM32Core/compat/` |
| 2.21 逐字节原版 | `firmware/AM32Core/upstream/` |
