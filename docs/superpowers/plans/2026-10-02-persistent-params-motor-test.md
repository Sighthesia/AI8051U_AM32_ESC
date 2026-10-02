# 持久化参数与固定占空比电机测试 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 为 P3.0/P3.1 调试串口增加 Flash 持久化的节点参数配置，以及带双命令授权、占空比上限、超时和硬保护门控的固定占空比电机台架测试。

**Architecture:** 保留 `default_settings[192]` 作为编译期默认参数镜像，在 `0xFFF800` 参数页保存一个独立、带 magic/version/length/CRC16 的小型运行参数记录；上电先校验记录，失败则恢复默认值。运行时节点号由该记录覆盖 `ESC_NODE_ADDRESS`，但编译期节点号继续作为没有有效记录时的安全 fallback。调试命令解析保留在 `debug_uart.c`，Flash 参数页操作放入独立硬件模块，固定占空比测试状态由 AM32 主循环消费并由 20kHz 路径/主循环共同强制停止。

**Tech Stack:** Keil C251 80251 C90、AI8051U IAP Flash、现有 P3.0/P3.1 软件 UART、AM32 2.21 状态机、现有 `tools/build-app.sh` 双 target 构建。

## Global Constraints

- 普通直烧布局保持 `0xFF0000`，不加入 bootloader。
- 电机控制逻辑逐字移植；测试命令只能注入输入请求，不直接改写 PWM、换相、PID 或保护判据。
- Flash 参数只在显式 `save` 时写入；运行时 `set` 不应自动擦写。
- Flash 参数页必须有 magic、版本、长度、CRC16；无效、擦除态、版本不兼容都恢复编译期默认值。
- 默认 `ESC_POWER_STAGE_ENABLE=0` 时，测试命令必须拒绝启动。
- `nFAULT`、看门狗、信号超时、`allOff()` 和故障锁存不能被调试命令绕过。
- 最大固定占空比 20%，最大测试时长 2000ms；测试租约到期自动停止。
- P3.0/P3.1 调试串口与 `ESC_BRINGUP_LED` 互斥。
- 每个独立功能阶段构建通过后使用中文 conventional commit；不提交 `app/Objects`、`app/Listings`、HEX、map、obj 或 `.codegraph`。

---

### Task 1: 参数页模型与 CRC16

**Files:**
- Create: `app/Inc/runtime_config.h`
- Create: `app/Src/runtime_config.c`
- Modify: `app/Mcu/8051u/Inc/eeprom.h:18-30`
- Modify: `app/Mcu/8051u/Src/eeprom.c:141-178`
- Modify: `app/AM32_AI8051U.uvproj`，两个 target 的 `Src` group
- Test: `tools/verify-runtime-config.py`

**Interfaces:**
- Produces `runtimeConfigLoad()`, `runtimeConfigSave()`, `runtimeConfigRestoreDefaults()`, `runtimeConfigIsValid()`, `runtimeConfigNodeAddress()` 和 `runtimeConfigSetNodeAddress(uint8_t)`。
- Produces `runtime_config_node` / `runtime_config_valid` 状态供 `debug_uart.c` 与 `esc_serial.c` 查询。
- `read_flash_bin()` 继续读取编译期默认数组；新增 `runtime_config_read_flash()` / `runtime_config_write_flash()` 负责真实 IAP 参数页。

- [ ] **Step 1: 写静态镜像校验脚本**

`tools/verify-runtime-config.py` 解析源文件并断言：记录 magic、version、length、node 范围、CRC16 多项式/初值、参数地址为 `0xFFF800`，并断言默认数组仍为 192 字节。

- [ ] **Step 2: 运行脚本确认当前实现缺失**

Run: `python3 tools/verify-runtime-config.py`

Expected: FAIL，明确报告 runtime config 接口或记录布局尚不存在。

- [ ] **Step 3: 定义参数记录和 CRC16 接口**

`runtime_config.h` 定义固定布局，不使用 C251 结构体自然对齐：

```c
#define RUNTIME_CONFIG_MAGIC0  0x52U
#define RUNTIME_CONFIG_MAGIC1  0x43U
#define RUNTIME_CONFIG_VERSION 1U
#define RUNTIME_CONFIG_NODE_MIN 1U
#define RUNTIME_CONFIG_NODE_MAX 2U
#define RUNTIME_CONFIG_FLASH_ADDRESS ((uint32_t)0xFFF800UL)

typedef struct runtime_config_record {
    uint8_t magic0;
    uint8_t magic1;
    uint8_t version;
    uint8_t length;
    uint8_t node_address;
    uint8_t reserved[3];
    uint16_t crc16;
} runtime_config_record_t;
```

CRC16 使用 bootloader/AM32 已有的 CRC-16/IBM 参数：poly `0xA001`、init `0`，覆盖从 `magic0` 到 `reserved[2]` 的 8 字节，写入 CRC 低字节在前、高字节在后。所有多字节写入用显式 `uint16_t/uint32_t`。

- [ ] **Step 4: 实现只读验证和默认回退**

`runtimeConfigLoad()` 从 `0xFFF800` 读取 10 字节；只有 magic、version、length、node `1..2`、CRC 全部正确才设置 `runtime_config_valid=1`。否则使用 target 编译期 `ESC_NODE_ADDRESS`，并将 `runtime_config_valid=0`。

- [ ] **Step 5: 实现 IAP 页擦除、写入、回读校验**

复用 `app/Mcu/8051u/Src/eeprom.c` 的 IAP 寄存器约定，但参数页必须在 `0xFFF800`，擦除粒度 512 字节；擦除只发生在显式 `runtimeConfigSave()`。写入完整 512 字节页镜像，未使用字节填 `0xFF`，写完逐字节回读验证。失败返回 0，不改变当前运行参数。

- [ ] **Step 6: 运行静态验证**

Run: `python3 tools/verify-runtime-config.py`

Expected: PASS，确认地址、记录长度、CRC 和安全节点范围。

- [ ] **Step 7: 构建并提交参数页阶段**

Run: `tools/build-app.sh`

Expected: `AM32` 和 `AM32_B` 均 `0 Error(s)`，编译期 C 类告警为 0；提交：

```bash
git add app/Inc/runtime_config.h app/Src/runtime_config.c app/Mcu/8051u/Inc/eeprom.h app/Mcu/8051u/Src/eeprom.c app/AM32_AI8051U.uvproj tools/verify-runtime-config.py
git commit -m "feat(config): 增加 Flash 持久化节点参数"
```

### Task 2: 上电加载与运行时节点号

**Files:**
- Modify: `app/Src/main.c:140-150,496-503,1720-1755`
- Modify: `app/Src/esc_serial.c:145-160,306-350`
- Modify: `app/Src/debug_uart.c:15-190`
- Modify: `app/Inc/common.h:53-85`
- Modify: `app/Inc/runtime_config.h`
- Test: `tools/test-runtime-config-flow.py`

**Interfaces:**
- `main()` calls `runtimeConfigLoad()` before `loadEEpromSettings()` and before `escSerialBootReport()`.
- `escSerialOwnErpmByte()` uses `runtimeConfigNodeAddress()` rather than compile-time `ESC_NODE_ADDRESS` for the runtime frame selection.
- Debug status prints both compile-time fallback and active node/persistence validity.

- [ ] **Step 1: 写配置流静态测试**

`tools/test-runtime-config-flow.py` 检查源码顺序：`runtimeConfigLoad()` 在 `loadEEpromSettings()` 前，`runtimeConfigSave()` 只从 debug command path 调用，KISS parser 不再使用唯一的编译期地址作为运行时索引。

- [ ] **Step 2: 运行测试确认失败**

Run: `python3 tools/test-runtime-config-flow.py`

Expected: FAIL，报告 runtime config 尚未接入 main/KISS/debug UART。

- [ ] **Step 3: 接入上电加载**

在 `main()` 中执行：

```c
runtimeConfigLoad();
loadEEpromSettings();
```

顺序要求：参数页只决定节点地址，AM32 192 字节默认参数仍由 `loadEEpromSettings()` 处理；不能让无效 Flash 记录阻止固件启动。

- [ ] **Step 4: 接入运行时节点索引**

`escSerialOwnErpmByte()` 读取 `runtimeConfigNodeAddress()`，节点 1 取 eRPM0，节点 2 取 eRPM1；其余协议校验保持不变。启动报告和 debug `status` 显示 active node、`cfg=flash/default`。

- [ ] **Step 5: 实现 debug 配置命令**

在 `debugUartPoll()` 添加：

```text
set node 1
set node 2
save
load
defaults
status
```

规则：

- `set node` 只改运行值，不写 Flash；
- `save` 校验节点、关闭功率级、写页、回读成功后返回 `OK saved`；
- `load` 从 Flash 重载，失败返回 `ERR invalid`；
- `defaults` 恢复编译期 target 节点并标记未保存，不擦写 Flash；
- `status` 返回 active node、Flash validity、armed/running、fault、zc、KISS frames_ok。

- [ ] **Step 6: 运行配置流测试并构建**

Run: `python3 tools/test-runtime-config-flow.py && tools/build-app.sh`

Expected: PASS；两个 target `0 Error(s)`，无新增 C 类 warning。

- [ ] **Step 7: 提交运行时节点阶段**

```bash
git add app/Src/main.c app/Src/esc_serial.c app/Src/debug_uart.c app/Inc/common.h app/Inc/runtime_config.h tools/test-runtime-config-flow.py
git commit -m "feat(config): 支持调试串口修改并持久化节点号"
```

### Task 3: 固定占空比测试状态

**Files:**
- Create: `app/Inc/motor_test.h`
- Create: `app/Src/motor_test.c`
- Modify: `app/Src/main.c:407-420,1320-1510,1810-1840,2080-2090`
- Modify: `app/Mcu/8051u/Src/peripherals.c:128-150`
- Modify: `app/Mcu/8051u/Inc/peripherals.h:100-115`
- Modify: `app/Src/debug_uart.c:124-175`
- Modify: `app/AM32_AI8051U.uvproj`，两个 target 的 `Src` group
- Test: `tools/test-motor-test-safety.py`

**Interfaces:**
- `motorTestArm(void)`, `motorTestRun(uint8_t duty_percent, uint16_t duration_ms)`, `motorTestStop(void)`, `motorTestPoll(void)`, `motorTestIsActive(void)`。
- `motorTestRequestedInput(void)` returns AM32 input-scale value `47..447` for 0..20% fixed duty, or `0` when inactive.
- `motorTestFaulted(void)` returns latched command fault state.

- [ ] **Step 1: 写安全静态测试**

`tools/test-motor-test-safety.py` 必须检查：

```text
max_duty == 20
max_duration == 2000
test run requires armed authorization
test run checks ESC_POWER_STAGE_ENABLE
test run checks driverFaultPresent/driverFaultLatched
timeout calls motorTestStop/allOff/driverDisable
```

- [ ] **Step 2: 运行测试确认失败**

Run: `python3 tools/test-motor-test-safety.py`

Expected: FAIL，因为 motor_test 模块不存在。

- [ ] **Step 3: 实现测试状态与租约**

`motor_test.c` 保存 `armed`, `active`, `duty_percent`, `deadline_ticks`。`motorTestArm()` 只在 `ESC_POWER_STAGE_ENABLE` 编译策略允许且 `driverFaultPresent()==0` 时授权；`motorTestRun()` 再次检查授权、故障、电机未处于正常运行、占空比 `1..20`、时长 `1..2000ms`。

时间基准使用已有 `tenkhzcounter` 或 20kHz tick；到期调用：

```c
motorTestStop();
allOff();
driverDisable();
```

停止必须清除 `armed/running/input/duty_cycle_setpoint` 相关测试注入状态，但不能清除硬件故障锁存。

- [ ] **Step 4: 通过 AM32 输入链注入固定占空比**

在 `setInput()` 进入正常输入映射前，以最高优先级处理 `motorTestIsActive()`：返回 `motorTestRequestedInput()`，不改 PID/换相函数。测试输入映射为 `47 + duty_percent * 2000 / 100`，最大值为 `447`，仍由原有 `startMotor()`、`commutate()`、nFAULT、过流和失联链路处理。

- [ ] **Step 5: 在主循环和安全路径调用轮询/停止**

主循环每轮调用 `motorTestPoll()`；`driverFaultPresent()` 变为故障时立刻调用 `motorTestStop()`。正常 `signaltimeout` 超时也必须停止测试，避免测试命令绕过失联保护。

- [ ] **Step 6: 添加调试命令**

在 `debugUartPoll()` 添加：

```text
test arm
test run 10 2000
test stop
```

命令规则：

- `test arm` 只授权，不启动；返回 `OK armed`；
- `test run` 需要已授权，否则 `ERR not-armed`；
- duty 大于 20 或 duration 大于 2000 返回 `ERR range`；
- `ESC_POWER_STAGE_ENABLE=0` 返回 `ERR power-disabled`；
- nFAULT/锁存故障返回 `ERR fault`；
- `test stop` 始终有效并返回 `OK stopped`；
- 每次 `test run` 重新设置租约，不能无限延长旧测试。

- [ ] **Step 7: 运行安全测试、双 target 构建**

Run: `python3 tools/test-motor-test-safety.py && tools/build-app.sh`

Expected: PASS；A/B `0 Error(s)`，编译期 C 类 warning 为 0；现有 L16/L30 基线之外不增加其他链接告警。

- [ ] **Step 8: 提交电机测试阶段**

```bash
git add app/Inc/motor_test.h app/Src/motor_test.c app/Src/main.c app/Src/debug_uart.c app/Mcu/8051u/Src/peripherals.c app/Mcu/8051u/Inc/peripherals.h app/AM32_AI8051U.uvproj tools/test-motor-test-safety.py
git commit -m "feat(test): 增加受保护的固定占空比电机测试"
```

### Task 4: 文档与最终镜像

**Files:**
- Modify: `AGENTS.md`
- Modify: `.specs/2026-10-01-direct-firmware-bringup.md`
- Create: `tools/debug-uart-console.py`

**Interfaces:**
- Console helper opens a selected `/dev/ttyUSB*` or `/dev/ttyACM*` at 19200 8N1, sends commands, prints responses, and never sends `test run` automatically.

- [ ] **Step 1: 添加人工控制台工具**

The helper must support:

```text
python3 tools/debug-uart-console.py /dev/ttyUSB0
```

It forwards typed lines and prints returned lines; it must not issue motor commands during startup.

- [ ] **Step 2: 更新 AGENTS 操作说明**

Document the Flash parameter lifecycle, `set node/save/load/defaults`, the two-step motor-test sequence, 20%/2000ms limits, USB-UART wiring, and the requirement to remove the P3 waveform probe when debug UART is enabled.

- [ ] **Step 3: Update acceptance log**

Mark the new request completed only after static safety tests, both builds, default configuration check, and final HEX address/range verification.

- [ ] **Step 4: Final verification and commit**

Run:

```bash
python3 tools/verify-runtime-config.py
python3 tools/test-runtime-config-flow.py
python3 tools/test-motor-test-safety.py
tools/build-app.sh
git diff --check
```

Expected: all scripts PASS; both targets `0 Error(s)`; default flags are `ESC_DEBUG_UART_ENABLE=1`, `ESC_BRINGUP_LED=0`; no `.codegraph` or generated build artifacts staged.

## Execution Result

- [x] Task 1: Flash runtime-node record with CRC16, page erase/write/readback verification.
- [x] Task 2: Runtime node loading, KISS eRPM selection, and `set node/save/load/defaults/status` commands.
- [x] Task 3: Guarded fixed-duty test commands with 20%/2000ms limits, normal AM32 arming requirement, nFAULT/timeout stop, and dedicated bench build switch.
- [x] Task 4: Debug console helper, AGENTS documentation, static checks, A/B build verification, and bench image generation.

Final commits:

- `a70bbba feat(config): 支持调试串口修改并持久化节点号`
- `342e892 feat(test): 增加受保护的固定占空比电机测试`
- `88f96e9 feat(test): 增加持久化节点配置与台架测试镜像`

## Follow-up: Self-announcing Debug UART

`debug_uart.c` now emits `AM32-AI8051U node=.. fw=.. clk=..` once per second while the motor is idle, and echoes every received line back as `HS ... rx=N echo=<text>`. The two directions are now separately diagnosable. Timing count happens in the 20 kHz ISR (`debugUartTick()`); transmission happens in the main loop (`debugUartService()`), because `debugUartWriteByte()` spins.

Host-side one-shot check: `python3 tools/debug-uart-smoke.py /dev/ttyACM0`.

Default debug-UART A/B: `code=18239 const=1747`, `0 Error(s), 33 Warning(s)`, zero compile-time C warnings.

## Follow-up: Hardware UART1 Bring-up Image

The software debug UART never produced a byte on the Horco probe. Rather than guess, `app/Mcu/8051u/Src/uart_bringup.c` provides a minimal image that removes every software-UART variable: UART1 is switched back to its native P3.0/P3.1 via `S1_S = 0b00` (the flight image uses `0b10` -> P1.6/P1.7), the TMR2 baud generator is reused unchanged, and both directions are polled with no interrupt enabled. No PWM/ADC/comparator/commutation timer is initialised.

`tools/build-uart-bringup.sh` builds it and restores the checked-in defaults afterwards. One non-obvious requirement: `configSystemClock()` must be called explicitly, because it normally lives inside `initCorePeripherals()` and `initAfterJump()` only sets `IAP_TPS`.

Result: `code=16221 const=1479`, `0 Error(s), 38 Warning(s)`, zero compile-time C warnings. Default image unchanged at `code=18239 const=1747`, `0 Error(s), 33 Warning(s)`.

## Follow-up: Software UART TX Ring Buffer and Interrupt Priority

The hardware UART1 bring-up image proved P3.0/P3.1, the probe VCOM and the host side are all fine, isolating the failure to the software UART. Two structural defects were fixed:

1. `debugUartWriteByte()` was blocking (521 us per byte at 19200, 21 ms for a 40-char line) and held `EX4 = 0` for the whole byte, so the device was deaf for ~19 ms every second. TX now goes through a 64-byte ring buffer drained by the TMR3 ISR; RX only yields for the frame in flight.
2. TMR3 and the 20 kHz loop were both at interrupt level 1, so neither could preempt the other and a 52 us bit period could be overrun. TMR3 is now level 2 (`PS3H=1, PS3=0`): it preempts the 20 kHz loop but stays below the commutation chain (level 3).

Result: `code=18414 const=1747`, `0 Error(s), 33 Warning(s)`, zero compile-time C warnings.
