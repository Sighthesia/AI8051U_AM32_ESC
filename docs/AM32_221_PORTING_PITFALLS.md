# AM32 移植到 AI8051U 的坑

> 记录分支 `am32-221-upgrade` 上把 AM32 2.21 的 `main.c` 接进本工程时踩到的坑。
> 每条都附现象、原因、修法。**按「下次会不会再踩」排序**，不是按发生顺序。
>
> 最终状态：`ss15hold221` = `b0556a3f` / code 15647，台架实测正常转速、正常电流。

## 一、最容易再踩的：赋值在一个被屏蔽的函数里

**三个不同的 bug，同一个形状。**

2.21 在它自己的 `loadEEpromSettings()` 里初始化了一批全局变量。本工程用的是
`Mcu/8051u/Src/eeprom.c` 里的版本（2.18 血统），所以 2.21 那份整个在 `#if 0` 里。
结果是：**这些变量保持 BSS 零值（或旧的初值），而依赖它们的代码以为已经被设好了。**

| 变量 | 没被赋值时的值 | 后果 |
|---|---|---|
| `temp_advance` | 2（2.18 的单位，7.5°/步）| 2.21 用 `(ci*t)>>6`（0.9375°/步），提前角变成 1.875° 而非 15° |
| `polling_mode_changeover` | 0 | `if (ci < 0)` 永不成立 → 永远留在轮询模式 → 转速上不去 |

**排查方法（这是本文档最有用的一条）**：

功能不工作时，先 `grep` 它依赖的全局变量，然后看**唯一赋值点是不是在
`#if 0` 屏蔽的 `loadEEpromSettings()` 里**。

```fish
grep -rn "<变量名> *=" firmware/Src/main.c | head
# 如果只在 ~600-820 行（loadEEpromSettings 内）出现，就是这个问题
```

**修法**：把赋值搬到 `Mcu/8051u/Src/eeprom.c` 的 `loadEEpromSettings()` 末尾，
并在对应头文件加 `extern` 声明。注意 `main.c` 里的定义要保留（那是 `?MAIN` 段的
实体），只是赋值点搬家。

## 二、同一行代码在两版里含义相反

`commutate()` 的这两行，两个版本**文字完全相同**：

```c
rising = step % 2;
```

但含义相反，因为 `step` 的基准不同：

| | `step` 范围 | 相函数调用 | 同一相函数的 `rising` |
|---|---|---|---|
| 2.21 | 1..6 | `comStep(step)`，内部 `step-1` 查表 | 1,0,1,0,1,0 |
| 原版 | 0..5 | `comStepTable[step]` 直接查表 | 0,1,0,1,0,1 |

**六相全部反相。** `rising` 决定 `interruptRoutine()` 等哪个比较器边沿，反相后
过零在错误的边沿触发。

**现象**：转速低、电流从 1.1 A 涨到 **4 A**、力矩剧烈抖动（像刹车/反转）。

**修法**：`rising = (step - 1) % 2`（反向时 `!((step - 1) % 2)`）。

**教训**：从别的分支搬代码时，「逐字相同」不等于「语义相同」。要看它依赖的变量
在两边是不是同一个域。

## 三、混用两套约定

八个核心换相函数（`commutate` / `interruptRoutine` / `PeriodElapsedCallback` /
`zcfoundroutine` / `getBemfState` / `advanceincrement` / `startMotor` /
`changeCompInput`）**必须整体切换，不能只切一个**。

只把 `commutate()` 换成 2.21、其余七个保持原版时，两套 `step` 约定共存，同一个
`step` 值在两边差一个相 → 换相时刻偏移 → 同样的 4 A / 抖动。

**用 `.map` 文件一眼看出谁是谁**：

```fish
grep -E "\?PR\?COMMUTATE\?" firmware/DirectApp/Listings/BenchRun/AI8051U_BenchRun.map | grep INSEG
# ?PR?COMMUTATE?_?MAIN        <- 2.21（main.c）
# ?PR?COMMUTATE?_?COMMUTATE   <- 原版（commutate.c）
```

## 四、相函数不能读独立变量（机理未查明）

**实测两次**：九个相函数读 `temp_comp_pwm` 时转速减半；只把这九处改回读
`eepromBuffer.eeppack.comp_pwm` 就恢复全速。其余改动全部保留。

两个镜像只差 **9 个字节**（每个相函数一个立即数），**指令序列相同、`.lst` 周期
计数也相同**，去掉 `volatile` 后 hex 逐字节不变。所以不是限定符问题，也不是读汇编
能发现的问题。

**确定的是规则，不是机理**：相函数里读独立变量慢，读设置字段正常。

**但 2.21 的运行时逻辑要改写这个变量**（coast/brake on zero throttle、back-EMF
timeout），所以不能简单删掉。解法是一个宏：

```c
/* peripherals.h */
#define SET_TEMP_COMP_PWM(v)  do { temp_comp_pwm = (uint8_t)(v); \
                                   ebuffer.eeppack.comp_pwm = (uint8_t)(v); } while (0)
```

6 个写入点全部改用它 → 运行时覆盖能到达相函数，相函数不必读那个掉速变量。
`C-09` 静态检查守着这条规则（负向验证过）。

## 五、构建与环境

### 5.1 `Objects/` 必须清

UV4 是增量编译，只按源文件时间戳重编。切换 Define 不改源文件，**上一个变体的
`.obj` 会被链进下一个**，结果依赖构建顺序。`build_variants.py` 每次构建前清空
`Objects/BenchRun` 就是为了这个。

### 5.2 探针编译必须给 `MODEL(XSMALL)`

单独用 `C251.EXE` 编译上游 `main.c` 时，不给 `MODEL` 会报：

```
?DT? : segment too big (act=192, max=128)
```

工程设的是 `MemoryModel=3`（XSmall，变量默认进 edata），探针用了编译器默认的
Small（变量进 data），而 data 段只有 128 字节。**这看起来像代码问题，其实是编译
选项问题。**

### 5.3 C251 是 C90

上游 2.21 用了这些 C99/C11 特性，都要改：

| 特性 | 改法 |
|---|---|
| 设计化初始化器 `.Kp = 10` | 按结构体字段顺序的位置初始化 |
| `_Static_assert` | 负数组大小技巧 `char x[cond ? 1 : -1];` |
| `for (int i = 0; ...)` | 声明提到块首 |
| `AM32_FLASH_SECTION(".file_name")` | C251 无此语法，注释掉 |
| `<stdint.h>` | 用本工程的 `mcu.h`（C251 没有标准头）|

### 5.4 隐式声明会让参数传错

**`main.c` 缺 `#include "phaseouts.h"` 时，`comStep(char)` 被 C90 隐式声明，
参数恒被读成 0。** 后果：范围检查 `1..6` 全部失败，相函数一次都不执行，`CCER`
恒为 0，电机不转。

诊断方法：在 `comStep()` 里记 `newStep` 直方图，发现 `h[0]` 独占全部调用。
加上头文件后，构建警告从 149 降到 135（14 个隐式声明警告消失）。

**教训**：C90 不报「缺原型」，只报 `warning C140: undefined; assuming extern`。
**把这类警告当错误看。**

## 六、不要执行破坏性验证

为了「验证保护机制有效」**两次真的覆盖了基线镜像**：

1. 用 `--force-archive` 构建 `ss15hold`，去验证契约文件的影响
2. 用 `--force-archive ss15hold` 去验证「显式命名可以覆盖」

**正确做法是检查代码路径，不要执行那个分支。** 恢复靠
`git checkout HEAD -- firmware/DirectApp/bench-variants/ss15hold/`，然后重建
`manifest.json`（sha 会被一起改掉）。

## 七、单次观测不是结论

曾经把「EDATA 布局决定转速」写进文档并提交，依据是 `expC` 测到低速。
**复测同一个 hex 得到全速**，结论当场作废。

那次误判的形状：四个镜像 code 全为 15393 字节，唯一差异是两个 EDATA 变量地址，
就把相关性当成了因果，**每个镜像只测了一次**。而 `expC` 和 `expD` 之间只差 2 字节，
都在 EDATA 初值表里（启动时把 0 写到某个地址），从机理上不可能改变稳态转速。

**规则：任何「某变量/某地址导致低速」的判断，至少复测一次再写进文档。**

## 七点五、2.21 上游自身的 bug：`advanceincrement()` 判 `!forward`

**这是 AM32 2.21 上游的 bug，不是本工程适配引入的**
（`firmware/AM32Core/upstream/Src/main.c` 里同样是 `!forward`）。

```c
/* 2.21 */  if (!forward) { phase_A_position++; ... }
/* 原版 */  if (forward)  { phase_A_position++; ... }
```

**推理依据**：

```
commutate()      forward = 1  ->  step++
tenKhzRoutine()  phase_A_position = (step - 1) * 60 + enter_sine_angle
                 => step 递增时 phase_A_position 递增
所以 forward = 1 必须对应 phase_X_position++
```

**已排除「pwmSin 表方向相反」这个解释**：两版的 `pwmSin[]` 逐项相同
（180, 183, 186, ...）。

**后果**：正弦启动的相位斜坡反向。

**怎么验证的**：普通台架变体测不出——`input = 298` 走 `tenKhzRoutine` 的
`else` 分支，紧接着 `phase_A_position = 0` 把斜坡结果覆盖了。需要一个专门的
变体让 `input` 落在 `48..137`（正弦步进区间）：

```fish
# ss_sine 变体：use_sine_start=1 + throttle=100
python3 tools/build_variants.py ss_sine
```

实测：**启动平滑、电流 0.17 A、转动较平稳**。修复前方向反了会表现为卡顿、
反向或无法起转。

**注意 `ss_sine` 跑的是 926 rpm 的开环正弦步进，不是闭环换相**，抖动是这种模式
的固有特性（无位置反馈，每步靠 `delayMicros(180)` 推进），不是缺陷。

## 八、断电瞬间的力矩变化（未查证）

断电后母线电压缓慢下降、转子仍在转时，会有一瞬间的力矩变化。可能是正常的：
BEMF 随电压下降而比例变化，控制器仍在尝试换相。2.21 的 back-EMF timeout 逻辑
（`INTERVAL_TIMER_COUNT() > 45000`）就是处理这个场景的。

**未验证，不声称已解决。**

## 附：最终分工

| 部分 | 来源 |
|---|---|
| `main()`、`tenKhzRoutine()`、`getSmoothedCurrent()` | 2.21 `main.c` |
| 八个核心换相函数 | 2.21 `main.c` |
| `loadEEpromSettings()`、`saveEEpromSettings()`、`setInput()` | 本工程 `eeprom.c` / `input.c` |
| 相函数 | 本工程 `phaseouts.c`（读设置，不读 `temp_comp_pwm`）|

`docs/AM32_221_UPGRADE_ASSESSMENT.md` §2 的结论仍然成立：**2.21 在核心算法上
没有本平台需要的改进**。这次接入的价值在结构——`main.c` 现在可对照上游。
