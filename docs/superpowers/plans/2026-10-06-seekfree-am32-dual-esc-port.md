# Seekfree AI8051U 双路电调 AM32 移植实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 基于指定 Seekfree AI8051U BLDC 工程，恢复一个可由 C251 构建的双目标电调工程，接入 AM32 2.21 电机控制核心、网表对应硬件 HAL，以及广播油门和按节点应答串口协议。

**Architecture:** `app/` 采用 Seekfree C251 工程配置和 vendored SDK，但不直接使用示例 BLDC 算法。AM32 控制核心位于 `app/Src`，AI8051U 专用寄存器和实时外设位于 `app/Mcu/8051u`；板级寄存器 HAL 按时钟、GPIO、比较器、PWM、定时器、保护和启动编排拆分。`AM32` 与 `AM32_B` 通过不同 target include path 选择节点 1/2，UART1 在 P1.6/P1.7 上广播收帧，只有被地址点名的节点应答。

**Tech Stack:** Keil C251 / 80251 C90、AI8051U-34K64、uVision XML 工程、Wine 构建、Intel HEX、指定 Seekfree AI8051U SDK、AM32 2.21 C 源、Python 静态协议和镜像验证脚本。

## Global Constraints

- 电机控制算法、换相顺序、方向、PID、启动判据、限压限流、失步和失联判据逐字保持 AM32 2.21；只允许改变硬件寄存器、HAL 调用、延时、没有本板硬件的编译分支和 C251 类型宽度。
- `docs/ref/AI8051U_BLDC_Project/SEEKFREE_AI8051U_BLDC` 是 C251/Seekfree 工程基础；`docs/ref/AM32` 是控制核心来源；`docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18` 只作 AI8051U 电调寄存器和接口参考。
- 不直接编译 Seekfree 示例的 `bldc/motor_control.c`、`signal_input.c` 或通用 PWM/ADC/PIT 运行时作为 AM32 最终控制链。
- 外部 40MHz 晶振是唯一生产时钟路径；不加入运行期 IRC fallback。
- `MemoryModel=3`、`Optim=7`、`INTVECTOR(0x0000)`、`ReserveString=0xFF0003-0xFF1003`、`CLOCK(40000000)` 保持不变。
- PWM 使用 P0.0-P0.5 的 PWMA 三对互补输出，硬件死区由 `PWMA->DTR` 插入；换相必须使用 `PWMA->EGR=0x20` COM 事件，普通初始化更新只使用 `PWMA->EGR=0x01` UG 事件。
- BEMF 比较器使用 A=P4.6、B=P5.1、C=P5.0、合成中点 P4.5/P4.4 通路、输出 P4.1；BEMF 不作为 ADC 输入。
- ADC 使用 P0.6/ADC14 电流和 P1.0/ADC0 母线，`ADC_MILLIVOLT_REF=5000`、`VOLTAGE_DIVIDER=80`、`MILLIVOLT_PER_AMP=50`。
- P3.5 ENABLE 复位和故障时保持低；P3.3 nFAULT 为低时立即 `allOff()`、拉低 ENABLE 并解除 armed，回高自恢复，不锁死不停机。
- UART1 重映射到 P1.6/P1.7，P3.0/P3.1 保留 ISP；P1.6 高阻且上下拉关闭，P1.7 高速强推挽。
- FC->ESC 油门广播帧固定为 9 字节：`0x0F + eRPM[4] + throttle + counter + (throttle ^ counter) + CRC8`；节点 1/2 各取自己的 eRPM 槽位。
- `@1`/`@2` 命令只由目标节点执行并应答；`@0`/`@*` 和无地址行按广播执行且静默，不能让两颗 MCU 同时驱动应答总线。
- 生产镜像默认不包含主动日志、主动遥测、运行期参数写入或调试控制台；需要应答控制台时单独构建 service 镜像。
- 每个新增 `.c` 必须同时登记到 `AM32_AI8051U.uvproj` 的 `AM32` 和 `AM32_B` 两个 target；构建产物不入库。
- 每个阶段通过两个 target 的 `0 Error(s)` 构建；编译期 `warning C` 必须为 0，预期 L16/L30 链接器警告单独记录。
- 保留现有未提交的 `D docs/bringup/ai8051u-am32-validation.md`，不回滚或覆盖它。
- 每个阶段使用 conventional commit；提交消息使用英文，说明改动和原因。

---

## 文件结构和所有权

### 新建文件

- `app/AM32_AI8051U.uvproj`: 两个 C251 target，分别选择 `target/A` 和 `target/B`。
- `app/Inc/*.h`: AM32 公共头、节点无关硬件常量、9 字节协议接口和 image profile。
- `app/Src/*.c`: AM32 控制核心、编译期参数、串口协议和版本。
- `app/Mcu/8051u/Inc/*.h`: AI8051U HAL 兼容接口和 ISR 声明。
- `app/Mcu/8051u/Src/board_*.c`: 按职责拆分的板级寄存器实现。
- `app/Mcu/8051u/Src/phaseouts.c`: AM32 六步输出和 COM 事件。
- `app/Mcu/8051u/Src/adc.c`: ADC14/ADC0 配置和采样 ISR 共享值。
- `app/Mcu/8051u/Src/uart.c`: UART1/P1.6/P1.7 环形 RX/TX。service 镜像关闭
  PWM/ADC/比较器/TMR4，只保留 UART 控制台和 P4.1 约 1Hz 心跳，避免诊断口被
  20kHz 电机控制路径压住；production 保持完整控制链。
- `app/Mcu/8051u/Src/stc8051u_it.c`: 5 个 ISR 入口。
- `app/target/A/esc_node.h`、`app/target/B/esc_node.h`: 编译期节点地址。
- `app/libraries/`: 指定 Seekfree SDK 的只读副本。
- `tools/verify-esc-protocol.py`: host-side 9 字节油门帧、CRC 和地址静默规则测试。
- `docs/port/am32-function-matrix.md`: AM32 函数级移植对照表和每处差异理由。
- `docs/port/esc-serial-protocol.md`: 串口逐字节协议、寻址和双节点电平规则。
- `docs/port/netlist-pin-map.md`: 网表到 MCU 资源的逐脚映射。

### 修改文件

- `tools/verify-esc-build-contract.py`: 仅在最终源文件接口与既有 gate 不一致时，补齐串口/AM32/双 target 断言；不降低现有 PWM、向量、profile 和所有权检查。
- `tools/verify-isr-shared-state.py`: 仅在最终共享变量集合与 AM32 控制核心实际接口不同且有代码依据时更新；不删除 volatile/宽度检查。
- `tools/build-app.sh`、`tools/build-profile.sh` 及相关验证脚本：只补齐新工程需要的路径或协议检查，不改变生产镜像默认选择器。
- `AGENTS.md`: app 恢复后核对目录、构建和协议描述，删除已经不符合事实的旧结构说明；不改变硬件设计约束。
- `.specs/2026-10-06-seekfree-am32-dual-esc-port.md`: 按验收结果勾选，不重写已经确认的约束。

---

### Task 1: 恢复 Seekfree C251 双目标工程骨架

**Files:**
- Create: `app/AM32_AI8051U.uvproj`
- Create: `app/Inc/main.h`, `app/Inc/targets.h`, `app/Inc/esc_image_profile.h`, `app/Inc/nstdint.h`, `app/Inc/nstdbool.h`
- Create: `app/Inc/esc_serial.h`, `app/Src/esc_serial.c` (阶段 1 的无动作接口桩，阶段 5 替换为协议实现)
- Create: `app/Src/main.c`
- Create: `app/Mcu/8051u/Inc/mcu.h`, `app/Mcu/8051u/Inc/peripherals.h`, `app/Mcu/8051u/Inc/stc8051u_it.h`
- Create: `app/Mcu/8051u/Src/mcu.c`, `app/Mcu/8051u/Src/board_init.c`
- Create: `app/target/A/esc_node.h`, `app/target/B/esc_node.h`
- Create: `app/libraries/` with the selected files copied from `docs/ref/AI8051U_BLDC_Project/SEEKFREE_AI8051U_BLDC/libraries`
- Create: `tools/verify-app-project.py`
- Test: `tools/verify-app-project.py`, `tools/build-app.sh`

**Interfaces:**
- Consumes: Seekfree `project/mdk/seekfree.uvproj`, `libraries/zf_common`, C251 startup/library files, and `tools/build-app.sh` target names.
- Produces: `AM32` and `AM32_B` targets, include path heads `.\target\A`/`.\target\B`, output names `AM32_AI8051U`/`AM32_AI8051U_b`, and a `main()` that keeps ENABLE low and does not enable the bridge.

- [ ] **Step 1: Copy only the vendor SDK files needed by the first link.**

Copy the Seekfree `zf_common` headers required for `stc8051u_32bit.h`, `ai8051u_32bit.h`, compiler intrinsics, and startup support into `app/libraries/zf_common`. Copy the matching `START251.A51` and AI8051U MDU library from the reference/old AI8051U project into `app/libraries` or `app/Mcu/8051u/Lib`, preserving each upstream license header. Do not copy the example `bldc` directory into the build groups.

- [ ] **Step 2: Create the two node headers.**

```c
/* app/target/A/esc_node.h */
#define ESC_NODE_ADDRESS 1U
#define ESC_TARGET_NAME "AM32_AI8051U"
```

```c
/* app/target/B/esc_node.h */
#define ESC_NODE_ADDRESS 2U
#define ESC_TARGET_NAME "AM32_AI8051U_b"
```

Both headers must be guarded and must not define any control algorithm constant.

- [ ] **Step 3: Build the project XML from the Seekfree template.**

Set the device CPU string to `IRAM(0-0x7FF) XRAM(0x10000-0x17FFF) IROM(0xFF0000-0xFFFFFF) CLOCK(40000000)`, `MemoryModel=3`, `Optim=7`, `C251 MiscControls=INTVECTOR(0x0000)`, and `ReserveString=0xFF0003-0xFF1003`. Create exactly two top-level targets named `AM32` and `AM32_B`. Add the same initial C/H source groups to both targets, with only the first include path entry differing by `target/A` or `target/B`.

- [ ] **Step 4: Add a safe empty main and project checker.**

`main.c` must call `driverDisable()` before any peripheral initialization and then remain in a non-energizing loop. The skeleton owns a temporary no-op `driverDisable()` definition in `mcu.c`; Task 2 moves that single definition to `board_protection.c` before enabling the real GPIO safety path. `esc_serial.c` exports a no-op `escSerialInit()`/`escSerialPoll()` pair so the skeleton links without the AM32 core. `verify-app-project.py` must parse XML and reject missing targets, wrong memory model, wrong clock, missing target include heads, duplicate output names, and any source registered in one target but not the other.

- [ ] **Step 5: Run the first C251 build.**

Run:

```bash
python3 tools/verify-app-project.py
tools/build-app.sh AM32
tools/build-app.sh AM32_B
```

Expected: the XML checker passes, each build log contains `0 Error(s)`, and no generated `app/Objects` or `app/Listings` file is staged.

- [ ] **Step 6: Commit the skeleton.**

```bash
git add app tools/verify-app-project.py
git commit -m "feat: restore Seekfree AI8051U dual-target skeleton"
```

---

### Task 2: Implement the safety-first AI8051U board HAL

**Files:**
- Create: `app/Mcu/8051u/Inc/adc.h`, `app/Mcu/8051u/Inc/commutate.h`, `app/Mcu/8051u/Inc/phaseouts.h`, `app/Mcu/8051u/Inc/uart.h`
- Create: `app/Mcu/8051u/Src/board_clock.c`, `app/Mcu/8051u/Src/board_gpio.c`, `app/Mcu/8051u/Src/board_compare.c`, `app/Mcu/8051u/Src/board_pwm.c`, `app/Mcu/8051u/Src/board_timers.c`, `app/Mcu/8051u/Src/board_protection.c`, `app/Mcu/8051u/Src/phaseouts.c`
- Modify: `app/Mcu/8051u/Inc/mcu.h`, `app/Mcu/8051u/Inc/peripherals.h`, `app/Mcu/8051u/Src/mcu.c`, `app/Mcu/8051u/Src/board_init.c`, `app/Inc/targets.h`, `app/AM32_AI8051U.uvproj`
- Test: `tools/verify-app-project.py`, `tools/verify-board-init-order.py`

**Interfaces:**
- Consumes: Task 1 SFR headers, target constants, and the register layouts in `docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u`.
- Produces: the AM32 HAL symbols consumed by later tasks, including `initCorePeripherals()`, `enableCorePeripherals()`, `allOff()`, PWM accessors, timer initialization, comparator input selection, and ENABLE/nFAULT lockout.

- [ ] **Step 1: Define the hardware constants and C251 helpers.**

In `targets.h`, define the fixed board values with explicit widths:

```c
#define CPU_FREQUENCY_MHZ  40UL
#define PWM_FREQUNCY_HZ    20000UL
#define ADC_MILLIVOLT_REF  5000UL
#define VOLTAGE_DIVIDER    80U
#define MILLIVOLT_PER_AMP  50U
#define BAUD_RATE          115200UL
#define DEAD_TIME          35U
```

In `mcu.h`, define `INTERRUPT(n) interrupt n`, `__enable_irq()`, `__disable_irq()`, atomic 16-bit timer read/write helpers, the AI8051U PWM register structure, and the missing P4 interrupt SFR declarations. Do not import an SDK `main(x)` macro.

- [ ] **Step 2: Implement clock and protection before enabling any peripheral.**

`board_clock.c` shall configure the external 40MHz oscillator and expose `configSystemClock()`, `escClockFaultPending()`, and `escClockFaultBlink()`. It must not switch to IRC on failure. `board_protection.c` shall own `driverDisable()`, `driverEnable()`, `driverFaultPresent()` (pure live read, no latch, no halt), `escPowerStageEnabled()`, `escSetPowerStageEnable()`, `escResetCauseWdtFlag()`, `initAfterJump()`, `escSoftwareReset()`, and `IWDG_Init()`.

`driverDisable()` must set P3.5 low before PWM setup. `driverFaultPresent()` must read P3.3 active-low. The software reset path must use `IAP_CONTR=0x20` with `SWBS=0`, never an infinite loop or ISP reset.

- [ ] **Step 3: Implement the netlist GPIO and UART pin mode contract.**

`board_gpio.c` must configure PWM pins for PWMA, BEMF pins for comparator input, P0.6/P1.0 for ADC, P3.3 input, P3.5 output low, and P1.6/P1.7 exactly as follows:

```c
P1_MODE_IN_HIZ(GPIO_ModePin_6);
P1_PULL_UP_DISABLE(GPIO_ModePin_6);
P1_PULL_DOWN_DISABLE(GPIO_ModePin_6);
P1_MODE_OUT_PP(GPIO_ModePin_7);
P1_SPEED_HIGH(GPIO_ModePin_7);
P1_DRIVE_HIGH(GPIO_ModePin_7);
```

Enable `EAXFR` before writing the extended `P1PU`, `P1PD`, `P1SR`, and `P1DR` registers. Do not configure P3.0/P3.1 as application outputs.

- [ ] **Step 4: Implement PWMA init and six-step output operations.**

`board_pwm.c` must contain the exact invariant-bearing writes:

```c
PWMA_PS   = 0x55;
PWMA->CR2 = 0x21;
PWMA->DTR = DEAD_TIME;
PWMA->EGR = 0x01;
```

`phaseouts.c` must implement AM32 phase functions and issue only `PWMA->EGR = 0x20` after commutation writes. `allOff()` must disable all channels and call the protection layer to keep ENABLE low. Do not put COM events in the PWM initialization module.

- [ ] **Step 5: Implement comparator and timer configuration.**

`board_compare.c` must select the three BEMF positive inputs and the P4.4/P4.5 negative path, route comparator output to P4.1, and provide `CMP_Init()`. `board_timers.c` must own TMR0, TMR1, TMR4, TMR2 baud generation, and PWMB shutdown. TMR4 must be configured for `LOOP_FREQUENCY_HZ`; TMR0/TMR1 must use the same 1us contract later consumed by AM32 commutation timing.

- [ ] **Step 6: Implement the linear board initializer.**

`board_init.c` must expose:

```c
void initCorePeripherals(void);
void enableCorePeripherals(void);
```

The call order is:

```text
driverDisable -> configSystemClock -> GPIO_Init -> driverDisable
-> CMP_Init -> PWMA_Init -> TMR0_Init -> TMR1_Init -> TMR4_Init
-> UN_TIM2_Init -> UN_PWMB_Init -> ADC_Init -> UART1_Init
-> IWDG_Init -> EA=1 -> clock-fault gate -> nFAULT gate -> optional driverEnable
```

No call to `driverEnable()` may be reachable before the AM32 arming path and the nFAULT check.

- [ ] **Step 7: Run static HAL gates and build both targets.**

Run:

```bash
python3 tools/verify-esc-build-contract.py --source-only
python3 tools/verify-board-init-order.py
tools/build-app.sh
```

Expected: the board-init ownership/order checks pass; both targets link without C warnings; `peripherals.c` is absent because the HAL is split into the board owners. The broader build-contract gate is deferred until the AM32 source and compile-time parameter table exist in Task 4.

- [ ] **Step 8: Commit the safety HAL.**

```bash
git add app/Mcu/8051u app/Inc/targets.h app/AM32_AI8051U.uvproj tools/verify-board-init-order.py tools/verify-esc-build-contract.py
git commit -m "feat: add AI8051U safety and PWM HAL"
```

---

### Task 3: Add ADC, UART hardware paths, and the five interrupt entries

**Files:**
- Create: `app/Mcu/8051u/Src/adc.c`, `app/Mcu/8051u/Src/uart.c`, `app/Mcu/8051u/Src/stc8051u_it.c`
- Modify: `app/Mcu/8051u/Inc/adc.h`, `app/Mcu/8051u/Inc/uart.h`, `app/Mcu/8051u/Inc/stc8051u_it.h`, `app/Mcu/8051u/Inc/peripherals.h`, `app/AM32_AI8051U.uvproj`
- Create: `tools/verify-isr-vectors.py`
- Test: `tools/verify-isr-vectors.py`, `tools/verify-app-project.py`

**Interfaces:**
- Consumes: Task 2 board timers, comparator, PWM and target constants.
- Produces: `volatile uint16_t ADC_raw_volts`, `volatile uint16_t ADC_raw_current`, UART RX/TX byte functions, and exactly these vector entries: TMR0=1, UART1=4, ADC=5, TMR4=20, CMP=21.

- [ ] **Step 1: Add the ADC shared-state contract.**

Declare and define the two ADC values as `volatile uint16_t` in `adc.h` and `adc.c`. Configure ADC14 for P0.6 current and ADC0 for P1.0 bus voltage. The ADC ISR shall only capture a completed sample, select the next channel, and update the shared value; conversion-to-millivolt arithmetic remains in the AM32 20kHz path.

- [ ] **Step 2: Add UART1 ring buffers.**

Implement these functions in `uart.c`:

```c
void UART1_Init(void);
bit uartRxPop(uint8_t *byte);
bit uartTxPush(uint8_t byte);
void uartTxKick(void);
void uartRxFlush(void);
```

The UART ISR must clear RI before consuming SBUF, push only bytes into RX storage, and use the order clear TI -> write SBUF -> wait for TI when starting a TX burst. Keep TX and RX bounded; overflow drops bytes and sets a diagnostic counter without touching AM32 input state.

- [ ] **Step 3: Implement the five ISR entry points.**

`stc8051u_it.c` shall define:

```c
void COM_TIMER_IRQHandler(void) interrupt 1;
void CONTROL_UART_IRQHandler(void) interrupt 4;
void ADC_IRQHandler(void) interrupt 5;
void TWENTY_KHZ_IRQHandler(void) interrupt 20;
void CMP_IRQHandler(void) interrupt 21;
```

The bodies shall clear the relevant hardware flag and call only the matching HAL/AM32 callback. Do not add INT4/TMR3/software-UART handlers. Keep function-local declarations before statements for C251 C89.

- [ ] **Step 4: Add the vector and shared-state checkers.**

`verify-isr-vectors.py` shall parse the source declarations and require only vectors 1, 4, 5, 20, and 21. Do not run the full `verify-isr-shared-state.py` baseline yet: its expected declarations are AM32 globals created in Task 4. Update that checker only after the actual implementation has documented shared variables, never by weakening the `volatile` or width checks.

- [ ] **Step 5: Build and inspect the generated map.**

Run:

```bash
python3 tools/verify-isr-vectors.py
python3 tools/verify-app-project.py
tools/build-app.sh
```

Expected vector source declarations are 1, 4, 5, 20, and 21; after the first link, map locations must be `FF000B`, `FF0023`, `FF002B`, `FF00A3`, and `FF00AB`; each target has the same five entries and no vector above 31. The full build-contract command is moved to Task 4 after `targets.h`, `eeprom.c`, `phaseouts.c`, and `uart.c` are complete.

- [ ] **Step 6: Commit the interrupt and peripheral paths.**

```bash
git add app/Mcu/8051u app/AM32_AI8051U.uvproj tools/verify-isr-vectors.py tools/verify-isr-shared-state.py
git commit -m "feat: add AI8051U ADC UART and interrupt paths"
```

---

### Task 4: Port the AM32 2.21 control core and compile-time defaults

**Files:**
- Create: `app/Inc/common.h`, `app/Inc/functions.h`, `app/Inc/signal.h`, `app/Inc/sounds.h`, `app/Inc/eeprom.h`, `app/Inc/firmwareversion.h`, `app/Inc/kiss_telemetry.h`, `app/Inc/version.h`, `app/Inc/dshot.h`
- Create: `app/Src/main.c`, `app/Src/functions.c`, `app/Src/signal.c`, `app/Src/sounds.c`, `app/Src/eeprom.c`, `app/Src/firmwareversion.c`, `app/Src/kiss_telemetry.c`
- Modify: `app/Inc/targets.h`, `app/Inc/main.h`, `app/Mcu/8051u/Inc/peripherals.h`, `app/Mcu/8051u/Inc/commutate.h`, `app/Mcu/8051u/Inc/phaseouts.h`, `app/Mcu/8051u/Inc/adc.h`, `app/AM32_AI8051U.uvproj`
- Create: `docs/port/am32-function-matrix.md`
- Test: `tools/verify-am32-function-matrix.py`, `tools/verify-isr-shared-state.py`, `tools/build-app.sh`

**Interfaces:**
- Consumes: Task 2/3 HAL symbols and `esc_serial.h` placeholder interface `escSerialPoll()`.
- Produces: AM32 globals and functions used by ISR/HAL, including `tenKhzRoutine()`, `interruptRoutine()`, `PeriodElapsedCallback()`, `startMotor()`, `setInput()`, `zcfoundroutine()`, `doPidCalculations()`, `map()`, `getAbsDif()`, `get_crc8()`, and `update_crc8()`.

- [ ] **Step 1: Copy the AM32 public headers and remove unsupported platform includes.**

Start from the corresponding files in `docs/ref/AM32/Inc`. Keep AM32 type names and public symbols, replace STM32/NXP/GD32 header includes with `main.h`, `nstdint.h`, `nstdbool.h`, and the AI8051U HAL headers. Keep `fastPID` field widths explicit and do not introduce `float` into the real-time path.

- [ ] **Step 2: Port the default state and parameter table.**

Port the AM32 global defaults used by the control loop. Store the complete `default_settings[192]` in `eeprom.c` as compile-time data. `loadEEpromSettings()` must initialize the runtime settings from that array; `read_flash_bin()` may copy from the compile-time table, while `save_flash_nolib()` and `saveEEpromSettings()` must not erase or program flash.

- [ ] **Step 3: Port `functions.c` with the STC time-base branch.**

Keep `map`, `getAbsDif`, `get_crc8`, and `update_crc8` algorithmically identical. Replace only the platform timer read and delay implementation with AI8051U timer access and 40MHz-calibrated delay loops. Every multiplication involving `CPU_FREQUENCY_MHZ`, microseconds, PWM frequency, or ADC reference must use `UL` or an explicit `uint32_t` cast.

- [ ] **Step 4: Port the AM32 main control loop and signal semantics.**

Copy the bodies of `doPidCalculations`, `getSmoothedCurrent`, `commutate`, `PeriodElapsedCallback`, `interruptRoutine`, `startMotor`, `setInput`, `tenKhzRoutine`, `advanceincrement`, and `zcfoundroutine` from AM32 2.21. Replace only HAL calls, unsupported MCU branches, temperature input, and the input source. `setInput()` must continue to receive 1000..2000 microseconds, 0 stop semantics, and the original deadband/threshold behavior.

- [ ] **Step 5: Remove unsupported input and bootloader paths without changing control decisions.**

Do not add `dshot.c`, DroneCAN, CRSF, PWM/PPM capture, bootloader checks, devinfo pages, or runtime parameter save paths to the target. Keep `dshot.h` only as a compatibility declaration header if the unchanged AM32 control source requires names; implement no hardware DShot receiver. Use the serial adapter from Task 5 as the only `newinput` producer.

- [ ] **Step 6: Port sound functions conservatively.**

Keep the AM32 startup tune control flow and timing semantics. Route tone output through the AI8051U PWM/timer HAL only where the target has a valid output path; no sound function may raise ENABLE or bypass nFAULT. If the board has no valid tone output, compile the output primitive as a no-op while preserving the AM32 call/return sequence and document the hardware reason in the matrix.

- [ ] **Step 7: Create the function matrix and static comparison checker.**

`docs/port/am32-function-matrix.md` must list every copied function, source line range, destination, and whether the only difference is register/HAL/type/unsupported-hardware adaptation. `verify-am32-function-matrix.py` shall require the named destination symbols and reject a missing core function or an unexpected DShot/DroneCAN source in the project groups.

- [ ] **Step 8: Build the core before adding protocol commands.**

Run:

```bash
python3 tools/verify-am32-function-matrix.py
python3 tools/verify-isr-shared-state.py
tools/build-app.sh
```

Expected: both targets link with zero C warnings; the map contains the five expected ISR vectors; no serial command or telemetry output exists yet.

- [ ] **Step 9: Commit the AM32 core.**

```bash
git add app/Inc app/Src app/Mcu/8051u/Inc docs/port/am32-function-matrix.md tools/verify-am32-function-matrix.py app/AM32_AI8051U.uvproj
git commit -m "feat: port AM32 2.21 control core to AI8051U"
```

---

### Task 5: Implement 9-byte broadcast throttle and addressed ASCII replies

**Files:**
- Create: `app/Inc/esc_serial.h`, `app/Src/esc_serial.c`
- Create: `tools/verify-esc-protocol.py`, `tools/debug-uart-console.py`
- Modify: `app/Src/main.c`, `app/Src/signal.c`, `app/Inc/common.h`, `app/Inc/targets.h`, `app/Mcu/8051u/Src/uart.c`, `app/Mcu/8051u/Inc/uart.h`, `app/AM32_AI8051U.uvproj`
- Create: `docs/port/esc-serial-protocol.md`
- Test: `tools/verify-esc-protocol.py`, `tools/debug-uart-console.py --help`

**Interfaces:**
- Consumes: Task 3 UART byte API, Task 4 `get_crc8()`, `newinput`, `signaltimeout`, node headers, and AM32 status globals.
- Produces:

```c
void escSerialInit(void);
void escSerialPoll(void);
void escSerialOnRxByte(uint8_t byte);
bit escSerialTakeThrottle(uint16_t *input_us);
bit escSerialCommandIsForNode(uint8_t address);
void escSerialReply(const char *text);
```

- [ ] **Step 1: Define the binary frame parser.**

Use a fixed state machine with `ESC_SERIAL_THROTTLE_LEN=9`. The only accepted frame head is `0x0F`. Collect bytes 1..8, verify `throttle ^ counter` at byte 7, calculate X.Over CRC8 over bytes 0..7, and reject a duplicate or backward counter relative to this node's last accepted counter. On failure, discard the candidate without changing `newinput`, `signaltimeout`, or the accepted-counter state.

- [ ] **Step 2: Map each node's throttle slot.**

For node 1 use `erpm[0]`; for node 2 use `erpm[1]`. If the required slot is not present in the received frame contract, treat the frame as stop for this node. On a valid frame, map exactly:

```c
newinput = (uint16_t)(1000UL + ((uint32_t)throttle * 1000UL) / 255UL);
signaltimeout = 0;
```

Do not alter AM32's `setInput()` thresholds, arming state, or direction logic.

- [ ] **Step 3: Add ASCII line framing and address filtering.**

Accept printable ASCII lines terminated by CR or LF. Parse `@1`, `@2`, `@0`, and `@*`; treat a line without a prefix as broadcast-compatible and silent. A node that is not the target must consume the line and perform no command action and no response. A broadcast line may execute only safe commands such as `stop`; all broadcast replies are suppressed.

- [ ] **Step 4: Implement the minimum command set.**

Implement `ping`, `status`, `report`, `stop`, and `?`. Targeted replies must include the node address. `stop` must clear input and call the AM32 safe shutdown path; it cannot directly enable or bypass the motor state machine. Production builds must compile the reply path out; service builds may compile it in.

- [ ] **Step 5: Prevent TX collision and UART self-echo.**

Use the bounded TX ring from Task 3. Only a targeted command can call `escSerialReply()`. Before starting a burst, disable REN briefly if required by the hardware loopback behavior; after the final TI, wait one character time, clear residual RX bytes, and restore REN. Never leave REN disabled during normal operation, and never send a startup line or unsolicited telemetry in production.

- [ ] **Step 6: Add host-side protocol tests.**

`verify-esc-protocol.py` must test:

```python
assert len(make_throttle_frame([11, 22, 33, 44], 128, 7)) == 9
assert decode_throttle(frame, node=1).input_us == 1501
assert decode_throttle(frame, node=2).slot == 22
assert decode_throttle(corrupt_crc(frame), node=1).accepted is False
assert route_command("@1 ping", node=1).reply == "target"
assert route_command("@1 ping", node=2).reply == "silent"
assert route_command("@* stop", node=1).reply == "silent"
```

Also test CR/LF termination, partial frames, bad XOR, duplicate counter, backward counter, ASCII bytes inside a failed binary candidate, and RX overflow resynchronization.

- [ ] **Step 7: Write the byte-level protocol document.**

Document the 9-byte offsets, CRC polynomial/initial value, counter rule, throttle mapping, address semantics, command replies, and the two-node TX collision rule in `docs/port/esc-serial-protocol.md`. Include the reference note that AM32 `kiss_telemetry.c` is the ESC->FC transmitter and is not the FC->ESC throttle parser.

- [ ] **Step 8: Run protocol and C251 checks.**

Run:

```bash
python3 tools/verify-esc-protocol.py
python3 -m py_compile tools/verify-esc-protocol.py tools/debug-uart-console.py
tools/build-app.sh
python3 tools/verify-esc-build-contract.py --source-only
```

Expected: all host tests pass, both targets build, and the source gate confirms UART1/P1.6/P1.7 and production-silent constraints.

- [ ] **Step 9: Commit the protocol.**

```bash
git add app/Inc/esc_serial.h app/Src/esc_serial.c app/Src/main.c app/Src/signal.c app/Inc/common.h app/Inc/targets.h app/Mcu/8051u/Src/uart.c app/Mcu/8051u/Inc/uart.h app/AM32_AI8051U.uvproj tools/verify-esc-protocol.py tools/debug-uart-console.py docs/port/esc-serial-protocol.md
git commit -m "feat: add addressed dual-ESC serial protocol"
```

---

### Task 6: Isolate production and service images

**Files:**
- Modify: `app/Inc/esc_image_profile.h`, `app/Inc/targets.h`, `app/Src/main.c`, `app/Src/esc_serial.c`, `app/AM32_AI8051U.uvproj`
- Modify: `tools/build-profile.sh`, `tools/build-app.sh`, `tools/verify-image-profile.py`, `tools/verify-esc-build-contract.py`
- Create: `tools/debug-uart-smoke.py`
- Test: `tools/build-profile.sh --list`, `tools/verify-image-profile.py`, `tools/verify-esc-build-contract.py --selftest`

**Interfaces:**
- Consumes: Task 5 command parser and Task 1 dual-target build helper.
- Produces: production profile with KISS receive and AM32 control only; service profile with targeted replies; profile artifacts stored under ignored `app/Objects/<profile>/` and production selector restored after every profile build.

- [ ] **Step 1: Define profile constants and compile-time guards.**

Keep the checked-in selector at `ESC_IMAGE_PROFILE_PRODUCTION`. Production defines `ESC_DEBUG_UART_ENABLE=0`, `ESC_RUNTIME_CONFIG_ENABLE=0`, `ESC_SERIAL_TELEMETRY_ENABLE=0`, `ESC_BRINGUP_LED=0`, and all diagnostic/write switches as 0. Service enables only the addressed UART response path and read-only status/report support. No profile may enable the power stage automatically.

- [ ] **Step 2: Gate command replies without changing AM32 input.**

Production shall compile `escSerialReply()` into a no-op that does not touch TX registers. Service shall compile the targeted reply path. Both profiles must continue parsing the 9-byte throttle frame and applying AM32 signal timeout behavior.

- [ ] **Step 3: Make the profile helper transactional.**

`tools/build-profile.sh <profile>` must validate the profile, back up the selector, switch only that line, build both targets, copy the profile HEX files under `app/Objects/<profile>/`, delete default-path HEX files before restoring production, restore the selector in a trap, rebuild production, and verify the final selector. An interrupted or failed profile build must not leave a diagnostic selector or diagnostic HEX at the default path.

- [ ] **Step 4: Add smoke-test framing.**

`debug-uart-smoke.py` shall send `@1 ping\r\n` and require a node-1 response in service mode; it shall also support `@2 ping` and verify that a targeted wrong-node request produces no response within the timeout. It must not claim that production should answer.

- [ ] **Step 5: Run every profile and source self-tests.**

Run:

```bash
python3 tools/verify-image-profile.py
python3 tools/verify-esc-build-contract.py --selftest
tools/build-profile.sh production
tools/build-profile.sh service
python3 tools/verify-image-profile.py
```

Expected: each build reports `0 Error(s)`, profile outputs are copied under the selected profile directory, and the source tree is restored to production.

- [ ] **Step 6: Commit image isolation.**

```bash
git add app/Inc/esc_image_profile.h app/Inc/targets.h app/Src/main.c app/Src/esc_serial.c app/AM32_AI8051U.uvproj tools/build-profile.sh tools/build-app.sh tools/verify-image-profile.py tools/verify-esc-build-contract.py tools/debug-uart-smoke.py
git commit -m "feat: isolate production and service ESC images"
```

---

### Task 7: Add final dual-target image gates and port documentation

**Files:**
- Create: `tools/verify-esc-image.py`
- Create: `docs/port/netlist-pin-map.md`, `docs/port/am32-function-matrix.md` if not completed in Task 4
- Modify: `AGENTS.md`, `.specs/2026-10-06-seekfree-am32-dual-esc-port.md`, `tools/verify-esc-build-contract.py`
- Test: `tools/build-app.sh`, `tools/verify-app-project.py`, `tools/verify-esc-build-contract.py`, `tools/verify-esc-image.py`, `tools/verify-isr-vectors.py`, `tools/verify-isr-shared-state.py`

**Interfaces:**
- Consumes: all source and profile outputs from Tasks 1-6.
- Produces: a repeatable final gate proving both images have the expected vectors, source profile, UART/PWM/CMP/ADC invariants, no generated artifacts are tracked, and the documentation matches the delivered tree.

- [ ] **Step 1: Implement the image parser gate.**

`verify-esc-image.py` must parse Intel HEX and MAP, reject extended-address records, require reset at relative address 0, require only vector slots 1/4/5/20/21 with LJMP at `8*n+3`, verify erased vector tails, verify the 34KB program bound, and check the MAP/HEX pair belongs to the expected target output.

- [ ] **Step 2: Write the netlist mapping document.**

`docs/port/netlist-pin-map.md` must list pad, pin, net, function, firmware owner, and validation method for P1.6/P1.7, P3.0/P3.1, P3.3, P3.5, P5.6/P5.7, P5.0/P5.1, P4.5, P4.1, P4.6, P0.6, P0.0-P0.5, VCC, and P1.0. Explicitly state that the BEMF path uses the comparator and that P3.0/P3.1 remain ISP.

- [ ] **Step 3: Update repository guidance to the actual tree.**

Update `AGENTS.md` only after the tree exists. It must describe `app/Inc`, `app/Src`, `app/Mcu/8051u`, `app/target/A|B`, `app/libraries`, the two build targets, the 9-byte broadcast frame, `@1`/`@2` addressed replies, silent broadcast commands, and the production/service image distinction. Keep all existing hardware safety facts and the rule that generated outputs are not committed.

- [ ] **Step 4: Run the full final gate.**

Run:

```bash
tools/build-app.sh
python3 tools/verify-app-project.py
python3 tools/verify-esc-build-contract.py --source-only
python3 tools/verify-esc-image.py --target AM32 app/Objects/AM32_AI8051U.hex app/Listings/AM32_AI8051U.map
python3 tools/verify-esc-image.py --target AM32_B app/Objects/AM32_AI8051U_b.hex app/Listings/AM32_AI8051U_b.map
python3 tools/verify-isr-vectors.py
python3 tools/verify-isr-shared-state.py --selftest
python3 tools/verify-esc-protocol.py
python3 -m py_compile tools/*.py
git diff --check
git status --short --ignored app/Objects app/Listings
```

Expected: both target logs contain `0 Error(s)` and zero C warnings; all static gates pass; only ignored generated files exist under `app/Objects` and `app/Listings`.

- [ ] **Step 5: Update the task contract from verification evidence.**

Check each `C-*` and `AC-*` item in `.specs/2026-10-06-seekfree-am32-dual-esc-port.md` against a command result or an explicit not-yet-on-board measurement. Mark build/static items complete only after the commands above pass. Leave physical waveform, ADC, zero-cross, CPU-load, and dual-node bus measurements unchecked until performed on hardware.

- [ ] **Step 6: Commit final gates and documentation.**

```bash
git add tools/verify-esc-image.py tools/verify-app-project.py tools/verify-esc-build-contract.py tools/verify-isr-vectors.py tools/verify-isr-shared-state.py tools/verify-esc-protocol.py docs/port AGENTS.md .specs/2026-10-06-seekfree-am32-dual-esc-port.md
git commit -m "test: add final dual-ESC image and protocol gates"
```

---

## Completion Gate

- [ ] `AM32` and `AM32_B` each build from the checked-in production selector with `0 Error(s)` and zero compile-time C warnings.
- [ ] Production images contain AM32 KISS receive and control logic but no unsolicited diagnostic or telemetry transmission.
- [ ] Service image replies only to the addressed node; broadcast commands execute silently.
- [ ] The 9-byte throttle parser, node slot selection, CRC, counter rejection, and AM32 `newinput`/`signaltimeout` injection pass host tests.
- [ ] HAL ownership, COMG/UG event separation, P1.6/P1.7 mode, PWM mux, dead time, five vectors, and target output mapping pass static gates.
- [ ] No Seekfree example BLDC control source or unsupported AM32 DShot/DroneCAN input source is compiled into the final targets.
- [ ] No `app/Objects`, `app/Listings`, `.hex`, `.map`, `.obj`, or `.codegraph` artifact is staged.
- [ ] Physical validation remains explicitly recorded: external 40MHz, six PWM waveforms/dead time, P4.5 comparator midpoint, ADC scaling, 20kHz load, nFAULT lockout, single-node reply, and two-node silent broadcast behavior.
