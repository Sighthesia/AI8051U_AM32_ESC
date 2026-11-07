# 2.21 适配层

## 这个目录里有什么

| 文件 | 参与构建 | 作用 |
|---|---|---|
| `am32_221_compat.h` | ✅ | 名字映射：上游的 `tim1_arr`/`TIMER1_MAX_ARR` → 本工程的 `pwm_arr`/`PWM_MAX_ARR`，以及上游头文件里与本工程冲突的声明 |
| `README.md` | — | 本文 |

**这里曾经有一份 `main_221_adapted.c`，已删除。** 它是一份手工同步的
`firmware/Src/main.c` 副本，在 2.21 接入的试错过程中被改了几十次之后，与实际构建
的文件差了 300 行。手工同步的副本必然腐烂，留着只会让人以为那是「适配版源码」。
**唯一的真相是 `firmware/Src/main.c`。**

## 本工程的改动在哪里

全部在 `firmware/Src/main.c`，用三种注释前缀标记：

| 前缀 | 数量 | 含义 |
|---|---|---|
| `[compat]` | 105 | 2.21 与本工程数据模型的桥接：被注释掉的重复定义、`eeppack` 路径、变量声明 |
| `[bisect]` | 24 | 八个核心换相函数的 `#if 0` / `#if 1` 开关 |
| `[Direct App]` | 15 | 本工程的安全链、平台适配、以及对 2.21 语义差异的修正 |

列出全部改动：

```fish
grep -n "/\* \[\(Direct App\|compat\|bisect\)" firmware/Src/main.c
```

## 从历史提交里取回某个功能

**不要** `git checkout <后来的sha> -- firmware/` 把整棵树换回来，那会把当时的速度
问题一起带回来（2026-11-05 的教训）。

正确做法：

1. 从当前可用的源码状态出发
2. 一次只取一个提交的改动：
   ```fish
   git show <sha> -- firmware/Src/... | git apply
   ```
3. 构建并**实机验证转速与电流**
4. 一旦变慢，回退这一步并记录

**后一个提交可能依赖前一个**，所以顺序不能跳。`739742b` 的诊断通道就是例子：
它建立在之前 16 个提交之上，单独摘取时 7 个 hunk 有 5 个打不上。

**先测量再改**——见 `AGENTS.md` §排查方法论。

## 结构上的已知问题

### `upstream/` 不参与构建

`firmware/AM32Core/upstream/` 的 35 个文件**一个都不在 `uvproj` 里**。它只服务于
`tools/am32_provenance.py --check`（校验逐字节原版），没有任何代码路径引用它。

所以「上游代码」在本工程里是**参照物**，不是**构建输入**。`firmware/Src/main.c`
是 2.21 的代码加上本工程的修改，两者混在一起。

### 升级成本接近重做

换 AM32 2.22 需要：

1. 手工 diff `upstream/Src/main.c` 新旧两版
2. 在 `firmware/Src/main.c`（2583 行）里逐处找对应位置
3. **重新踩一遍所有已知的坑**——没有任何机制阻止它们重现

已知会重现的坑（详见 `docs/AM32_221_PORTING_PITFALLS.md`）：

| 坑 | 症状 |
|---|---|
| `rising = step % 2` 在两种 `step` 约定下含义相反 | 六相极性全反 → 4 A、剧烈抖动 |
| 上游新增全局变量的赋值点在本工程屏蔽的 `loadEEpromSettings()` 里 | 变量停在 0/旧值 → 功能静默失效 |
| 八个核心函数只切一个 | 两套 `step` 约定共存 → 换相偏移一相 |
| 相函数读独立变量 | 转速减半（机理未明）|

### 升级路径：`tools/am32_upgrade_diff.py`

「上游文件参与构建」在 AI8051U 上**不可能**——C251 是 C90，编译不了 2.21 的
设计化初始化器（15 处）、`_Static_assert`（1 处）、`for (int i = ...)`（5 处）。
这不是适配问题，是编译器代差。

所以目标是**让升级可执行**，而不是让上游文件参与构建。做法是一个对比脚本：

```fish
# 当前本工程改了哪些函数、为什么
python3 tools/am32_upgrade_diff.py --port-only

# 换版本时：哪些函数两边都改了（= 必须人工审查的清单）
python3 tools/am32_upgrade_diff.py \
    --old firmware/AM32Core/upstream/Src/main.c \
    --new /path/to/am32-2.22/Src/main.c
```

输出分三类：

| 类别 | 含义 | 处理 |
|---|---|---|
| **changed on both sides** | 上游改了、本工程也改过 | **人工审查**，这是唯一需要读代码的部分 |
| upstream changed, port did not | 只上游改了 | 直接取上游版本 |
| port changed, upstream did not | 只本工程改了 | 保留本工程版本 |

差异还会自动分类：`mechanical only`（`eeppack` 路径、平台宏改名，可脚本化重放）
vs `N marker(s)`（本工程的设计改动，有注释可查）。

当前结果：17 个函数里本工程改了 10 个，其中 4 个是纯机械改名、5 个有标记、
1 个是 port-only 的 `changeCompInput`。

**这个脚本不消除升级成本，但把「重读 2583 行」缩小到「审查两边都改过的函数」。**

## 如果将来要做规范化重构

`docs/AM32_221_HOOK_DESIGN.md` 里的六个钩子（H1–H6）就是为这个准备的：钩子已经
实现并验证（`firmware/Src/direct_app_hooks.c`），但 `main()` 的改动仍然是直接的。

重构的顺序应当是：

1. 让 `upstream/Src/main.c` 参与构建
2. 本工程的改动全部改造成钩子调用 + 宏
3. 用 `[Direct App]` 标记逐个核对
4. **每步台架验证转速与电流**（这是硬约束，不能跳）

**这是重做工程级别的工作**，不是升级。`docs/AM32_221_UPGRADE_ASSESSMENT.md` §5
列了完整的五步路径。
