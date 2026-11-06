# AM32 2.21 `main.c` 适配记录

> **这个目录里的 `main_221_adapted.c` 不是 AM32 2.21 原版。**
> 原版在 `firmware/AM32Core/upstream/Src/main.c`，由
> `tools/am32_provenance.py --check` 逐字节保护。
>
> 这里的文件是「2.21 的函数体 + 本工程的数据模型」，为了让 C251 能编译它
> 而做了一整套改动。**不要把两者混淆，也不要把这个文件复制回 `upstream/`**
> ——那会让 provenance 校验失败，而那是它应有的行为。

## 为什么需要适配而不是「接入」

2.21 的 `main.c` 与 `upstream/Inc/common.h`、`upstream/Inc/eeprom.h` 配套，
那两套头文件假定**扁平全局变量**：

```c
extern EEprom_t eepromBuffer;      /* 扁平 */
extern uint16_t TIMER1_MAX_ARR;
```

本工程用的是嵌套结构和不同的定时器命名：

```c
eepromBuffer.eeppack.comp_pwm              /* 嵌套 */
eepromBuffer.eeppack.name.v4.max_ramp      /* EEPROM v4 双视图 */
pwm_arr / PWM_MAX_ARR                      /* 不是 tim1_arr */
```

两套头文件同名（`common.h`、`eeprom.h`、`targets.h`）且内容完全不同，
不能同时 include。所以「接入 `main.c`」这条路不存在，只有「适配」。

## 改动清单（按性质分类）

| 类别 | 数量 | 做法 |
|---|---|---|
| 全局变量重复定义 | **110** | 注释掉上游定义，改用本工程的（类型取本工程的宽版本）|
| EEPROM 字段路径 | **231 处** | `eepromBuffer.X` → `eepromBuffer.eeppack.X`；v4 字段 → `...eeppack.name.v4.X` |
| C99 设计化初始化器 | 3 | `.Kp = 10` 等改为按结构体字段顺序的位置初始化 |
| C11 `_Static_assert` | 1 | 改为负数组大小的传统技巧 |
| C99 `for (int i` | 2 | 提到块首声明（C251 是 C90）|
| 段属性 | 1 | `AM32_FLASH_SECTION(".file_name")` 注释掉（C251 无此语法）|
| HAL 宏 | 2 | `TIM1_AUTORELOAD` → `PWM_MAX_ARR`，`RESET` → `0` |
| STM32 NVIC 优先级 | 1 块 | `#if !defined(STC) && !defined(MCU_8051U)` 隔离 |
| 遥测发送 | 1 块 | 同上（本工程 `send_telem_DMA(void)` 与上游签名不同）|
| 头文件 | 16 行 | 上游 include 块替换为 `am32_221_compat.h` + 本工程头文件 |

**行数不变（2428 行）**——所有改动都是行内替换和注释。

## 编译验证

```fish
# 用工程实际的 MemoryModel（3 = XSmall，变量默认进 edata）
C251.EXE main_221_adapted.c MODEL\(XSMALL\) INCDIR\(...\)
```

结果：**0 error**。

**`MODEL(XSMALL)` 不能省。** 第一次编译时用了默认的 Small（变量进 data），
报 `?DT? : segment too big (act=192, max=128)`——上游有 192 字节的 data 变量，
而 C251 的 data 段只有 128 字节。工程的 `MemoryModel=3` 正是为此设置的。

## 还没做的事

适配到「能编译」为止。要真正接入还需要：

1. **从 `Mcu/8051u/Src/commutate.c` 删掉八个核心函数**（约 200 行），
   否则与 `main.c` 里的定义重复
2. **插入六个钩子**（见 `docs/AM32_221_HOOK_DESIGN.md`）
3. **相函数改为不读 `temp_comp_pwm`**（见设计文档 §6.1 的硬约束）
4. **台架验证整条安全链和转速**（无法省略）

## 与原版的关系

`tools/am32_provenance.py --check` 仍 PASS，因为它只校验
`firmware/AM32Core/upstream/`，而本文件在 `firmware/AM32Core/compat/`。

**如果将来有人把这个文件复制回 `upstream/`，provenance 会 FAIL。**
那是正确行为——`upstream/` 的语义是「逐字节原版」，一旦不是，就该报错。
