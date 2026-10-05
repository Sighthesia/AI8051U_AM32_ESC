# AM32 AI8051U Coreboard-Inspired Stabilization Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在不改变 AM32 电机控制逻辑的前提下，采用 `Coreboard_Demo` 的线性组织和分阶段验证方法，降低当前 AI8051U 双路 ESC 固件的启动、诊断和硬件层耦合。

**Architecture:** 保留已经针对本板验证过的 AI8051U 专用寄存器 HAL，不直接引入 `Coreboard_Demo` 的 PWM、ADC、PIT、GPIO 或 UART 驱动。先用编译期 image profile 把生产、服务、bench 和 bring-up 镜像隔离，再补齐跨 ISR 数据契约，随后把 `peripherals.c` 的启动编排和板级驱动按职责拆开；AM32 `app/Src` 控制逻辑只通过现有 HAL 接口运行。

**Tech Stack:** Keil C251 / 80251 C90、AI8051U-34K64、uVision XML 工程、Wine 构建、Intel HEX、现有 Seekfree SDK 作为只读寄存器/API 参考、Python 静态构建验证脚本。

## Global Constraints

- 电机控制逻辑逐字保留：换相、启动、PID、限流、限压、失步和失联判据不能改；只允许改硬件层组织、寄存器名、类型宽度和延时实现。
- 不直接编译 `Coreboard_Demo` 的 `zf_common_clock.c`、`zf_driver_pwm.c`、`zf_driver_adc.c`、`zf_driver_pit.c`、`zf_driver_gpio.c` 或 `zf_driver_uart.c` 进 ESC 默认镜像。
- `MemoryModel=3`、`Optim=7`、`INTVECTOR(0x0000)`、`ReserveString=0xFF0003-0xFF1003` 和 40MHz 工程配置保持不变。
- 生产镜像默认 `ESC_POWER_STAGE_ENABLE=0`、`ESC_MOTOR_TEST_ENABLE=0`、遥测关闭、无主动诊断输出、无调试控制台代码路径。
- 服务镜像可以保留控制台和运行期配置，但不能自动拉高 ENABLE，也不能绕过 nFAULT、看门狗、KISS 失联或 AM32 解锁链。
- P1.6/P1.7 保持 UART1 控制总线，P3.0/P3.1 保持 ISP；诊断镜像使用 P3.0/P3.1 时必须单独烧录并拔掉 ISP USB-UART。
- 所有新增 `.c` 必须同时登记到 `AM32_AI8051U.uvproj` 的 `AM32` 和 `AM32_B` 两个 target。
- 每个阶段都必须通过两个 target 的 `0 Error(s)` 构建；编译器 `warning C` 必须为 0，预期的 L16/L30 链接器警告单独记录但不扩大。
- 不提交 `app/Objects/`、`app/Listings/`、`.hex`、`.map`、`.obj` 或 `.codegraph/codegraph.db`。
- 每个独立阶段完成后提交 conventional commit；提交消息使用英文，说明改动和原因。

---

### Task 1: 建立当前硬件与镜像不变量基线

**Files:**
- Create: `tools/verify-esc-build-contract.py`
- Modify: `tools/build-app.sh` only if needed to expose the build log path without changing build semantics
- Test: `tools/verify-esc-build-contract.py`

**Interfaces:**
- Produces a zero/non-zero static gate for the production source tree and generated map/HEX files.
- Consumes `app/Inc/targets.h`, `app/AM32_AI8051U.uvproj`, `app/Mcu/8051u/Src/peripherals.c`, `app/Mcu/8051u/Src/phaseouts.c`, `app/Mcu/8051u/Src/uart.c`, and `app/Listings/*.map`.
- Does not alter firmware behavior or select a different image profile.

- [ ] **Step 1: Write the invariant checker**

Implement source assertions for the verified hardware contract:

```python
required_source_fragments = {
    "PWMA pin mux": "PWMA_PS   = 0x55",
    "PWM control preload": "PWMA->CR2 = 0x21",
    "PWM dead time": "PWMA->DTR  = DEAD_TIME",
    "COM update": "PWMA->EGR   = 0x20",
    "timer update": "PWMA->EGR = 0x01",
    "UART mux": "P_SW1 = (unsigned char)((P_SW1 & 0x3F) | 0x80)",
    "UART RX high impedance": "P1_MODE_IN_HIZ(GPIO_ModePin_6)",
    "UART TX enhanced drive": "P1_DRIVE_HIGH(GPIO_ModePin_7)",
}
```

Also assert that both target blocks contain `MemoryModel=3`, `Optim=7`,
`INTVECTOR(0x0000)`, and `ReserveString>0xFF0003-0xFF1003</ReserveString>`;
assert that `ESC_POWER_STAGE_ENABLE`, `ESC_MOTOR_TEST_ENABLE`, and
`ESC_BRINGUP_LED` default to 0; and assert that telemetry defaults to 0.

Parse each map file and assert these vector addresses:

```text
vector 1  -> FF000B
vector 4  -> FF0023
vector 5  -> FF002B
vector 20 -> FF00A3
vector 21 -> FF00AB
```

- [ ] **Step 2: Build the untouched baseline and run the checker**

Run:

```bash
tools/build-app.sh
python3 tools/verify-esc-build-contract.py
python3 tools/verify-runtime-config.py
python3 tools/test-runtime-config-flow.py
python3 tools/test-motor-test-safety.py
git diff --check
```

Expected: both targets build with `0 Error(s)`, all static checks pass, and no
source file is changed by the verification run.

- [ ] **Step 3: Record baseline measurements**

Record `Program Size`, `grep -cE 'warning C'`, and the final map code address for
both targets in the implementation log. These values are the comparison point
for every later profile or HAL extraction.

- [ ] **Step 4: Commit the verification gate**

```bash
git add tools/verify-esc-build-contract.py
git commit -m "test: add AM32 ESC hardware contract checks"
```

---

### Task 2: Introduce explicit production, service, bench, and bring-up profiles

**Files:**
- Create: `app/Inc/esc_image_profile.h`
- Create: `tools/build-profile.sh`
- Create: `tools/verify-image-profile.py`
- Modify: `app/Inc/targets.h:19-21,346-459,509-539`
- Modify: `app/Src/main.c:1989-2028`
- Modify: `app/Src/esc_serial.c:95-113,346-430`
- Modify: `app/Src/runtime_config.c:1-227`
- Modify: `app/Inc/runtime_config.h`
- Modify: `tools/build-bench.sh`
- Modify: `tools/build-uart-bringup.sh`
- Modify: `tools/build-full-bringup.sh`

**Interfaces:**
- `ESC_IMAGE_PROFILE` accepts production, service, bench, UART bring-up, full bring-up, and timing profiles.
- `tools/build-profile.sh <profile>` selects one profile temporarily, builds both node targets, copies ignored profile outputs, restores production, and rebuilds production.
- Production keeps KISS RX and AM32 control logic but compiles out debug UART, runtime Flash configuration, boot trace, reset diagnostics, motor test, telemetry, LED beacon, and raw UART diagnostics.
- Service enables the reply-only P1.6/P1.7 console and runtime node configuration, but keeps power-stage auto-enable and motor test disabled.
- Bench equals service plus `ESC_MOTOR_TEST_ENABLE=1`; it still starts with the power stage disabled and requires the existing explicit test command path.

- [ ] **Step 1: Add the profile header**

Create `app/Inc/esc_image_profile.h` with numeric profile constants, a default
production selector, and one block of derived flags. The production block must
set debug UART, runtime config, motor test, bring-up LED, reset diagnostics,
boot trace, telemetry, and power-stage enable all to 0. The service block sets
only debug UART, runtime config, reset diagnostics, and boot trace to 1. The
bench block adds motor test. UART/full bring-up profiles must not initialize
AM32 motor peripherals in their special main path.

The profile selector is changed only by the controlled build script. Do not use
C251 command-line `-D` definitions.

- [ ] **Step 2: Make `targets.h` consume the profile**

Include `esc_image_profile.h` immediately after `main.h`. Convert the existing
`#ifndef` defaults to compatibility guards so the profile values win. Do not
change pin constants, clock constants, PWM constants, ADC scaling, or safety
semantics.

- [ ] **Step 3: Gate runtime Flash configuration**

Wrap the IAP implementation in `runtime_config.c` with
`#if ESC_RUNTIME_CONFIG_ENABLE`. In the disabled branch provide the same public
functions with compile-time node fallback. `runtimeConfigNodeAddress()` must
still return `ESC_NODE_ADDRESS`; `runtimeConfigSave()` must return 0 and never
touch IAP registers. If C251 reports unused-parameter warnings, use the existing
volatile sink pattern from `eeprom.c`.

- [ ] **Step 4: Make the normal startup path linear**

For production and service profiles, keep one path in this order:

```c
initAfterJump();
initCorePeripherals();
runtimeConfigLoad();       /* service only */
loadEEpromSettings();
escSerialBootReport();     /* service only */
/* existing AM32 setup and playStartupTune() */
while (1) {
    /* debug poll only in service/bench */
    /* existing AM32 main-loop body */
}
```

Keep UART bring-up, soft-test, and full bring-up code only in their named
profiles. No profile may initialize the isolated UART loop and AM32 motor
peripherals together.

- [ ] **Step 5: Implement and test the profile build helper**

The helper must validate the profile, back up the profile header, select the
requested profile, run `tools/build-app.sh`, copy both HEX files under ignored
`app/Objects/<profile>/`, restore the header in a trap, and rebuild production.
Update existing bench/UART/full-bring-up scripts to delegate to it without
leaving a non-production selector in the source tree.

Run:

```bash
python3 tools/verify-image-profile.py
tools/build-profile.sh production
tools/build-profile.sh service
tools/build-profile.sh bench
tools/build-profile.sh uart-bringup
tools/build-profile.sh full-bringup
python3 tools/verify-image-profile.py
```

Expected: all profiles build with `0 Error(s)` and the working header is restored
to production after every invocation.

- [ ] **Step 6: Commit profile isolation**

```bash
git add app/Inc/esc_image_profile.h app/Inc/targets.h app/Inc/runtime_config.h \
        app/Src/main.c app/Src/esc_serial.c app/Src/runtime_config.c \
        tools/build-profile.sh tools/build-bench.sh tools/build-uart-bringup.sh \
        tools/build-full-bringup.sh tools/verify-image-profile.py
git commit -m "refactor: isolate AM32 ESC image profiles"
```

---

### Task 3: Make the cross-context ISR data contract explicit

**Files:**
- Create: `tools/verify-isr-shared-state.py`
- Modify: `app/Mcu/8051u/Inc/adc.h`
- Modify: `app/Mcu/8051u/Src/adc.c`
- Modify: `app/Inc/common.h`
- Modify: `app/Mcu/8051u/Inc/commutate.h`
- Modify: `app/Src/main.c`

**Interfaces:**
- ADC storage is declared `volatile uint16_t` in both `adc.h` and `adc.c`.
- Variables shared by main context, TMR4, CMP, TMR0, or ADC contexts have matching
  `volatile` qualifiers in every declaration.
- No arithmetic, control threshold, PID constant, register write, or ISR priority changes.

- [ ] **Step 1: Write the shared-state checker**

Require `volatile` on `ADC_raw_volts`, `ADC_raw_current`,
`commutation_interval`, `commutation_intervals`, `lastzctime`, `thiszctime`,
`waitTime`, `step`, `bemfcounter`, `running`, `old_routine`, `input`,
`signaltimeout`, and `PROCESS_ADC_FLAG`. Also compare definitions and `extern`
declarations in `adc.h`, `commutate.h`, `common.h`, and `main.c`.

- [ ] **Step 2: Run the checker before the fix**

Run:

```bash
python3 tools/verify-isr-shared-state.py
```

Expected: FAIL on the current missing qualifiers. This proves the checker is
testing the intended baseline.

- [ ] **Step 3: Apply qualifier-only changes**

Change only the declarations named by the checker. Keep widths, storage spaces,
initial values, algorithms, and comments about intentionally non-volatile data
unchanged unless the execution-context audit proves the comment is stale.

- [ ] **Step 4: Build and inspect assembly**

```bash
python3 tools/verify-isr-shared-state.py
tools/build-app.sh
grep -cE 'warning C' /tmp/am32-build.log
```

Inspect `app/Listings/main.lst` and `app/Listings/adc.lst` to confirm ADC values
are loaded from memory and no unexpected floating-point/helper routine entered
the 20kHz path.

- [ ] **Step 5: Commit the data-contract stage**

```bash
git add tools/verify-isr-shared-state.py app/Mcu/8051u/Inc/adc.h \
        app/Mcu/8051u/Src/adc.c app/Inc/common.h \
        app/Mcu/8051u/Inc/commutate.h app/Src/main.c
git commit -m "fix: qualify shared AM32 ISR state"
```

---

### Task 4: Extract a linear board initialization orchestrator

**Files:**
- Create: `app/Mcu/8051u/Inc/board_init.h`
- Create: `app/Mcu/8051u/Src/board_init.c`
- Modify: `app/Mcu/8051u/Inc/peripherals.h`
- Modify: `app/Mcu/8051u/Src/peripherals.c`
- Modify: `app/AM32_AI8051U.uvproj` in both target groups
- Create: `tools/verify-board-init-order.py`

**Interfaces:**
- `board_init.c` owns `initCorePeripherals()` and `enableCorePeripherals()`.
- Existing public function names and call sites remain unchanged.
- The exact current safety order remains:

```text
driverDisable -> configSystemClock -> GPIO_Init -> driverDisable
-> CMP_Init -> PWMA_Init -> TMR0_Init -> TMR1_Init -> TMR4_Init
-> UN_TIM2_Init -> UN_PWMB_Init -> ADC_Init -> UART1_Init
-> debugUartInit (service only) -> IWDG_Init -> EA=1
-> clock-fault gate -> driverFaultPresent / optional driverEnable
```

- [ ] **Step 1: Write the order checker**

Assert the ordered function occurrences above, assert `driverDisable` occurs
before and after `GPIO_Init`, and assert no `EA = 1` or `__enable_irq()` occurs
before `UART1_Init` and `IWDG_Init`.

- [ ] **Step 2: Move only the orchestration body**

Move the current `initCorePeripherals()` and `enableCorePeripherals()` bodies to
`board_init.c` without changing register values or conditionals. Leave all
register drivers, protection functions, timer functions, and exported symbols
in their current implementation file until the build is green.

- [ ] **Step 3: Register the source in both targets**

Add `board_init.c` to both `Mcu8051u` groups with `FileType=1`. Remove only the
duplicate old function bodies after the project links successfully.

- [ ] **Step 4: Build and check the order**

```bash
python3 tools/verify-board-init-order.py
tools/build-app.sh
python3 tools/verify-esc-build-contract.py
```

Expected: both targets link, no C warnings are added, and vector/PWM/UART
invariants remain unchanged.

- [ ] **Step 5: Commit the orchestration stage**

```bash
git add app/Mcu/8051u/Inc/board_init.h app/Mcu/8051u/Src/board_init.c \
        app/Mcu/8051u/Inc/peripherals.h app/Mcu/8051u/Src/peripherals.c \
        app/AM32_AI8051U.uvproj tools/verify-board-init-order.py
git commit -m "refactor: isolate board initialization order"
```

---

### Task 5: Split the verified AI8051U register HAL by responsibility

**Files:**
- Create: `app/Mcu/8051u/Src/board_clock.c`
- Create: `app/Mcu/8051u/Src/board_gpio.c`
- Create: `app/Mcu/8051u/Src/board_compare.c`
- Create: `app/Mcu/8051u/Src/board_pwm.c`
- Create: `app/Mcu/8051u/Src/board_timers.c`
- Create: `app/Mcu/8051u/Src/board_protection.c`
- Modify: `app/Mcu/8051u/Src/peripherals.c`
- Modify: `app/Mcu/8051u/Inc/peripherals.h`
- Modify: `app/AM32_AI8051U.uvproj` in both target groups
- Test: `tools/verify-esc-build-contract.py`

**Interfaces:**
- `peripherals.h` remains the compatibility HAL contract consumed by AM32 code.
- `board_clock.c` owns clock setup; `board_gpio.c` owns GPIO/beacons;
  `board_compare.c` owns CMP; `board_pwm.c` owns PWMA access;
  `board_timers.c` owns TMR0/TMR1/TMR4/TMR2; `board_protection.c` owns ENABLE,
  nFAULT, watchdog, and software reset.
- Function bodies are extracted mechanically; no control-law or register-value
  change is allowed in this task.

- [ ] **Step 1: Move clock and protection functions**

Move functions mechanically, build both targets, and compare vector addresses and
program-size reports. Do not call `zf_common_clock.c::clock_init()` or SDK delay
functions.

- [ ] **Step 2: Move GPIO and comparator functions**

Keep the P1.6/P1.7 mode sequence, nFAULT digital-input setup, BEMF analog-input
setup, P4.1 comparator output routing, and `CMPCR2=41` unchanged.

- [ ] **Step 3: Move PWM and timer functions**

Keep these exact invariants in the new owners:

```text
PWMA_PS = 0x55
PWMA->DTR = DEAD_TIME
PWMA->CR2 = 0x21
PWMA->BKR = 0x88
PWMA->EGR = 0x01 for UG
PWMA->EGR = 0x20 for COMG in phaseouts.c
TM0PS/TM1PS/TM4PS = CPU_FREQUENCY_MHZ - 1
TMR4 reload = 1000000 / LOOP_FREQUENCY_HZ
```

- [ ] **Step 4: Register all new sources and remove the empty shell**

Register all six new `.c` files in both targets. Remove `peripherals.c` only after
all symbols resolve and the invariant checker passes. Do not copy the Demo
`.uvproj` memory model, optimization, or warning suppression settings.

- [ ] **Step 5: Build and commit**

```bash
tools/build-app.sh
python3 tools/verify-esc-build-contract.py
python3 tools/verify-image-profile.py
python3 -m py_compile tools/*.py
git diff --check
git add app/Mcu/8051u app/AM32_AI8051U.uvproj tools/verify-esc-build-contract.py
git commit -m "refactor: split AI8051U board HAL modules"
```

---

### Task 6: Add timing-probe image and hardware validation gates

**Files:**
- Create: `tools/verify-esc-image.py`
- Create: `docs/bringup/ai8051u-am32-validation.md`
- Modify: `app/Inc/esc_image_profile.h`
- Modify: `app/Mcu/8051u/Src/stc8051u_it.c`
- Modify: `app/Mcu/8051u/Src/board_gpio.c`
- Modify: `tools/build-profile.sh`

**Interfaces:**
- `ESC_ISR_TIMING_PROBE` is enabled only by the timing profile.
- The probe toggles P3.0 at entry and exit of `TWENTY_KHZ_IRQHandler`; it does
  not write PWM, comparator, ADC, UART, or AM32 state.
- `tools/verify-esc-image.py <hex> <map>` parses Intel HEX and validates vectors,
  IROM bounds, and production safety conditions.

- [ ] **Step 1: Implement HEX/MAP verification**

Reject an image unless all five expected vectors exist at `0xFF0000 + 8*n + 3`,
the production image contains no vector outside 0..31, the image fits the 34KB
IROM window, and the source profile leaves power, motor test, telemetry, and
debug disabled. Report the exact failed address or flag.

- [ ] **Step 2: Add a timing profile and C251-safe probe**

Set timing debug=0, motor-test=0, power=0, telemetry=0, and bring-up LED=1.
Configure P3.0 push-pull and keep P3.1 idle high. In the ISR keep declarations at
the top and add only:

```c
#if ESC_ISR_TIMING_PROBE
    HEARTBEAT_LIVE_PIN = 1;
#endif
    tenKhzRoutine();
#if ESC_ISR_TIMING_PROBE
    HEARTBEAT_LIVE_PIN = 0;
#endif
```

- [ ] **Step 3: Document manual board validation**

Create `docs/bringup/ai8051u-am32-validation.md` with these checks: measure P4.5
as the three-phase resistor average; measure P3.0 period 50us and high-pulse load;
probe P1.7 before BAT54 and CTRL_TX after BAT54 for idle-high/start-bit behavior;
flash production A/B images and confirm silence until KISS/service input; test
single-node service replies; and verify bench timeout, nFAULT, and `test stop`
force `allOff()` plus `driverDisable()`.

- [ ] **Step 4: Run final gates and commit**

```bash
tools/build-profile.sh production
python3 tools/verify-esc-image.py \
  app/Objects/production/AM32_AI8051U.hex \
  app/Listings/AM32_AI8051U.map
python3 tools/verify-runtime-config.py
python3 tools/test-runtime-config-flow.py
python3 tools/test-motor-test-safety.py
git diff --check
git add tools/verify-esc-image.py docs/bringup/ai8051u-am32-validation.md \
        app/Inc/esc_image_profile.h app/Mcu/8051u/Src/stc8051u_it.c \
        app/Mcu/8051u/Src/board_gpio.c tools/build-profile.sh
git commit -m "test: add staged AI8051U ESC image validation"
```

---

## Completion Gate

- [ ] Production profile builds both node images with zero C warnings.
- [ ] Service, bench, UART bring-up, full bring-up, and timing profiles each build separately and restore production defaults.
- [ ] All static contract and image checks pass.
- [ ] `MemoryModel=3`, `Optim=7`, vector placement, PWM COMG/UG distinction, P1 mux, ADC channels, and nFAULT/ENABLE safety remain unchanged.
- [ ] No `Coreboard_Demo` SDK `.c` file is linked into the ESC project.
- [ ] The default image is KISS-only and silent until valid input; diagnostics are not in the default runtime path.
- [ ] P4.5, 20kHz period/load, P1.7/CTRL_TX after-diode waveform, single-node service response, and bench timeout/fault shutdown are recorded in the validation document.
- [ ] No generated artifacts or `.codegraph` database changes are staged.
