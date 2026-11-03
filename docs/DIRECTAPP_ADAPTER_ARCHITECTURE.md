# DirectAPP 适配层结构记录（供参考工程复用）

本文记录姊妹工程 `AI8051U_AM32_ESC_DirectAPP` 的 `firmware/AM32Port/` 适配层设计。
该工程**闭环换相抖动未解决、已归档**，但它的适配层结构经过大量台架验证，
其中有若干设计约定值得记录——无论将来是否复用，至少避免重新踩坑。

**前提说明**：该适配层的 PWM/相编码/占空比通路已由栅极实测证明**完全正确**
（11 项判定全通过），`AM32Port/` 本身不是抖动原因。抖动原因已排除 11 项候选，
软件差异方向穷尽。所以这里记录的是**可用的结构**，不是失败的设计。

## 1. 分层总览

```
firmware/AM32Core/upstream/        AM32 2.21 逐字节原版（只读，provenance 保护）
        ↓ tools/am32_c90_port.py   生成 C251 兼容变换
firmware/AM32Core/port-compat/     生产树（生成物，禁止手改）
firmware/AM32Core/bench-compat/    台架树（生成物，禁止手改）
        ↓
firmware/AM32Port/                 AI8051U 硬件适配层（本文主体，5294 行）
        ↓
firmware/AI8051U_Lib/              Seekfree 驱动库
```

关键原则：**AM32 拥有启动、换相、零交叉判定、输入算法、保护逻辑；
适配层只提供寄存器级原语，不实现任何电机控制算法。**

生成器 `tools/am32_c90_port.py` 做的是 C90 兼容变换（C251 编译器限制），
例如：
- `functions.c` 的 `getAbsDif` 参数由 `int` 改 `long`
- `map()` 加 `reentrant` 修饰与中点预计算
- `sounds.c` 的 `comStep(i/20)` 加 `(char)` 强转
- `33 * timerOne_reload` 强制 32 位乘积
- `dshot.c` 的 `computeDshotDMA` 把块内声明提到函数开头（C90）

**每一处变换都在生成器里带一行理由**，且 `--check` 可验证生成树与源一致。

## 2. 模块职责与规模

| 模块 | 行数 | 职责 |
|---|---|---|
| `board_safe.c` | 520 | **失效安全输出状态与构建期电机门禁**。核心契约见第 3 节 |
| `app_main.c` | 664 | DirectAPP 入口：时钟 → 安全 → 门禁 → 驱动握手 → 进入 AM32 核心 |
| `am32_pwm_8051u.c` | 773 | PWMA 后端：CCER/CCR 组字、COM 事件、六步角色表、死区 |
| `am32_core_glue.c` | 203 | AM32 2.21 契约桥接：`initAfterJump`/`initCorePeripherals`/`enableCorePeripherals` |
| `am32_comparator_8051u.c` | 196 | BEMF 比较器与零交叉适配：选相、边沿、`CMPCR2` 数字滤波 |
| `am32_eeprom_8051u.c` | 179 | 192 字节设置页在 IAP 中的读写 |
| `am32_timers_8051u.c` | 142 | Timer0（换相）与 Timer4（20 kHz）寄存器适配 |
| `am32_isr.c` | 122 | 中断向量：Timer0、Timer4、比较器 |
| `am32_adc_8051u.c` | 114 | 单次 ADC 后端（DMA 未启用） |
| `port_clock_safe.c` | 99 | 有界 40 MHz 时钟启动，晶振失败回落 IRC |

## 3. 最重要的契约：两个"安全输出"函数不能混用

这是该适配层最关键的设计，也是最容易出错的地方。

```c
void am32_port_safe_outputs(void)
{
    /* 复位、时钟失败、使能失败、空闲路径：ENABLE 必须为低。
     * 这是唯一会拉低 P3.5 的封装。 */
    safe_outputs_internal(1U);
}

void am32_port_core_entry_prepare(void)
{
    /* AM32 initAfterJump() 在 app_main 的驱动握手成功后调用。
     * 强制 PWM/比较器/中断/栅极状态安全，但不碰 P3.5：
     * DRV8320H 已经唤醒，这里写完整安全状态会立刻把它关断。 */
    safe_outputs_internal(0U);
}
```

**规则**：
- 任何"复位/故障/空闲"路径调用 `safe_outputs()`（拉低 ENABLE）
- AM32 核心入口调用 `core_entry_prepare()`（保持 ENABLE，只清 PWM/比较器/中断/栅极）

如果 `initAfterJump()` 错用了 `safe_outputs()`，会在握手成功后立即关断驱动器，
表现为"能起转但立刻停"。这个错误在开发中实际发生过，注释里明确记录。

## 4. 驱动使能握手

`am32_port_enable_driver()` 的顺序（`board_safe.c:271`）：

```c
am32_port_safe_outputs();                    /* 先确保全安全 */
if (((P0 & BOARD_GATE_MASK) == 0U)           /* 六个栅极输入全低 */
    && (PWMA_ENO == 0x00U)                   /* 输出使能关闭 */
    && (PWMA_BKR == 0x00U)                   /* MOE 关闭 */
    && (am32_port_nfault_asserted() == 0U)) { /* nFAULT 已释放 */

    /* ENABLE = P3.5。先写锁存低，再切推挽，再拉高 */
    ...
    system_delay_ms(2U);                     /* 等 tWAKE */
    /* 再次采样 nFAULT */
}
```

**三个要点**：
1. **先验证再使能**：四个条件全部满足才拉高 ENABLE，任一不满足返回失败
2. **锁存先行**：写锁存低 → 切推挽模式 → 拉高，避免切换瞬间毛刺
3. **唤醒后复查 nFAULT**：不只看握手时的状态

失败路径必须 `am32_pwm_all_off()` + `am32_port_disable_driver()`，**绝不能带着
使能状态返回失败**。

## 5. 构建期电机门禁

`am32_port_motor_gate()` 是唯一决定能否进入 AM32 核心的函数。条件：

```c
#if (DIRECT_APP_AM32_CORE_LINKED == 0)
    return 0U;                               /* 核心未链接：永不进入 */
#else
    if (am32_port_benchspin_prerequisites() == 0U) return 0U;
    if (am32_bench_eeprom_preflight() != AM32_BENCH_REASON_OK) return 0U;
    if (am32_port_nfault_asserted() != 0U) return 0U;
    return 1U;
#endif
```

默认值（生产镜像）：

```c
DIRECT_APP_MOTOR_ENABLE_ACK = 0     /* 未确认 */
DIRECT_APP_BLOCKERS_OPEN    = 0x1E  /* 五个 blocker 全开 */
```

**设计原则：编译成功不是使能电机的理由。** 必须有台架证据才能清 blocker，
且证据记录在构建报告里。

## 6. PWM 后端的核心不变式

`am32_pwm_8051u.c` 里有一条经过事故验证的不变式：

> **`CEN` 一旦置位就永不清除。**

原因（代码注释里完整记录）：PWM 模式 1 下 `OCiREF` 是 `CNT < CCR`。若在通道仍使能时
清除 `CEN`，而 `CNT` 恰好小于 `CCR`，则 `OCiREF` 永远为真，相输出**锁死为静态高电平**，
半桥高侧硬导通。

实际观测到的现象：A 相高侧输入（P0.0）保持 100% 高电平达 45.4 ms 无任何边沿，
而同桥臂低侧栅极每 4.020 ms 被脉冲 12 us。两个管子同时导通，DRV8320H 拉低 nFAULT
并在每次重试时释放约 11 us，产生 249 Hz 的直通"咔哒"声。

**正确做法**：`CEN` 在 `am32_pwm_init()` 启动一次，之后只用 MOE（`PWMA_BKR` bit15）
来释放/隔离桥臂。MOE 为低时输出被强制到空闲电平（`OISR = 0`），与 `CNT` 无关，
载波继续运行，重新使能不会产生锁死。

## 7. 六步角色表

`roles_for_step()` 用表而非 `switch`，便于静态检查计数：

| step | A | B | C |
|---|---|---|---|
| 1 | PWM | LOW | FLOAT |
| 2 | FLOAT | LOW | PWM |
| 3 | LOW | FLOAT | PWM |
| 4 | LOW | PWM | FLOAT |
| 5 | FLOAT | PWM | LOW |
| 6 | PWM | FLOAT | LOW |

每相恰好 1/3 步为 PWM、1/3 为 LOW、1/3 为 FLOAT。

**这套表已由栅极实测验证完全正确**（A 相 step1/2/3、B 相 step1/2/3/4，
共 11 项判定）。`apply_phase_states()` 的 CCER 组字、`set_ccr()` 通道映射、
`pwm_com_event()` 的 COMG 提交都正确。

### 7.1 LOW 相编码的两种选择

| 配置 | 效果 | 实测结果 |
|---|---|---|
| `LOW_PHASE_FLOAT = 0`（默认） | LOW 相 `CCxNE=1` + `CCR=ARR+1`，低侧静态导通（同步整流） | **能转**（有振动） |
| `LOW_PHASE_FLOAT = 1` | LOW 相两位全不设，靠体二极管续流 | **完全不转** |

去掉主动驱动的低侧后，每周期 nFAULT 脉冲几乎消失（41.8% → 0.1%），
说明那些脉冲来自换相时的导通重叠；但电机完全不转。

**未解问题**：参考工程（本工程）用浮空的做法却能转，说明本工程镜像里还有别的机制
在提供续流通路，至今未识别。这是两工程行为差异的关键，也是将来若要深入的起点。

## 8. 台架诊断通道

适配层留了几个可开关的可观测点，全部默认关闭、编译时完全消除：

| 宏 | 通道 | 用途 |
|---|---|---|
| `DIRECT_APP_COMM_TRACE_MARKER` | P4.1 | 每次 `comStep()` 翻转一次 |
| `DIRECT_APP_ISR_TRACE_MARKER` | P4.1 | Timer0/比较器 ISR 入口/出口边沿对 |
| `DIRECT_APP_CNT_PROBE` | P4.1 | 镜像 `CNT < CCR` 判断，验证计数器是否运行 |
| `DIRECT_APP_OPENLOOP_STEP_MARKER` | P4.1 | 脉冲个数 = 步号（1..6），可示波器解码 |

P4.1 是板上唯一可接入的诊断网络（`CMP_O_1/2`，`CMPOE=0` 时是纯 GPIO）。
这些宏**互斥**，因为都占用 P4.1。

**零开销可验证**：`grep` 生成的 MAP 文件，确认默认构建里对应符号数为 0。

## 9. 静态检查清单

适配层配套的 `tools/verify_port.py` 有 173 项检查，覆盖：

- 工程文件与 target 定义
- 引脚声明与网表一致性
- 安全输出契约（哪些函数允许拉低 ENABLE）
- 中断优先级与向量
- 生成树与源一致（`am32_c90_port.py --check`）
- provenance（`am32_provenance.py --check`）
- 各诊断宏的默认值与互斥关系
- 禁止在 ISR 里出现阻塞/UART/存储

**这些检查的价值在于：每次改动后能快速确认没有破坏既有契约。**
如果复用这套结构，建议一并复用这套检查。

## 10. 若要复用的建议

### 值得直接复用的

1. **两个安全输出函数的分离**（第 3 节）—— 这是核心，出错代价高
2. **驱动使能握手的四条件检查 + 唤醒后复查**（第 4 节）
3. **`CEN` 永不清除的不变式**（第 6 节）—— 有事故记录支撑
4. **六步角色表**（第 7 节）—— 已由栅极实测验证
5. **P4.1 诊断通道的互斥设计**（第 8 节）
6. **静态检查清单**（第 9 节）

### 需要重新考虑的部分

1. **`app_main.c` 的门禁顺序**：本工程（参考工程）把安全链嵌在 `main()` 里，
   可读性更好；DirectAPP 把它抽成 `app_main.c` + `board_safe.c`，
   每个边界都是"可能漏掉一次调用"的地方。
2. **生成器方案**：`am32_c90_port.py` 的价值是保持 AM32 原版逐字节一致，
   代价是每次升级要重新审视所有变换。如果 AM32 版本稳定，这个代价可以接受；
   如果频繁升级，手工维护一份适配过的源码可能更实际。
3. **EEPROM 双视图 union**：为了兼容 2.18 与 2.21 的设置页布局而引入，
   如果只用一个版本，直接改结构更简单。

### 不要复用的

1. **闭环抖动相关的任何"修复"**：11 项候选已全部排除，没有可复用的修复
2. **开环 fixture**：它是诊断工具，不是产品代码
3. **`am32_benchspin_eeprom.c` 的严格 preflight**：它绑定了 DirectAPP 的
   bench 镜像机制，与本工程的 `bench_run.c` 不兼容
