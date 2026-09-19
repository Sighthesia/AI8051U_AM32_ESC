# 网表串口电机速度调试实现计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在保留现有 UART1 ESC 控制链路的前提下，通过网表 `P3.0/RXD`、`P3.1/TXD` 提供 `115200 8N1` 的电机速度调试通信。

**Architecture:** 使用 Timer11 驱动软件 UART 的固定采样时序。Timer1 的换相间隔计时、Timer4 的 20 kHz 电机循环和 Timer0 的换相定时器保持不变。软件 UART 中断只负责收发单字节和缓存字节，主循环模块负责行协议解析、速度文本格式化和周期输出调度。

**Tech Stack:** Keil C251/uVision MCS-251、STC8051U 寄存器、现有 AM32 C 工程。

## Global Constraints

- 保留 UART1 的 `P1.6/P1.7` 复用和 `esc_uart_receive()` 控制路径。
- 网表调试端口使用 `P3.0/RXD` 与 `P3.1/TXD`，不改变电机控制行为。
- 通信参数固定为 `115200 8N1`，ASCII 行结束符为 `CRLF`。
- 支持命令 `RPM?`、`START`、`STOP`，周期输出间隔约 100 ms。
- 使用现有 `e_rpm * 10` 作为实际 RPM 输出，停机输出 `RPM=0`。
- 不占用 Timer1 换相间隔计时、Timer4 20 kHz 中断、Timer0 换相定时器或 UART1 中断。
- 生成的 `app/Objects/`、`app/Listings/` 文件不提交。

---

### Task 1: Add Software UART Interface

**Files:**
- Create: `app/Mcu/8051u/Inc/debug_uart.h`
- Create: `app/Mcu/8051u/Src/debug_uart.c`
- Modify: `app/AM32_AI8051U.uvproj:363-418`

**Interfaces:**
- Produces `debug_uart_init(void)`, `debug_uart_isr(void)`, `debug_uart_read_byte(uint8_t *byte)`, `debug_uart_write_byte(uint8_t byte)`.
- `debug_uart_isr()` is called only by the Timer1 ISR and does not parse commands.
- `debug_uart_read_byte()` returns non-zero only when a complete received byte is available.

- [ ] **Step 1: Define port and timing constants**

Define `DEBUG_UART_RX` as `P30`, `DEBUG_UART_TX` as `P31`, use Timer1 in 1T mode, and derive the reload value from `CPU_FREQUENCY_MHZ` and `BAUD_RATE`. Configure P3.0 as input-high impedance and P3.1 as push-pull output.

- [ ] **Step 2: Implement interrupt-driven receive state**

Use a start-bit detector on `P30`, sample at the middle of each bit, validate the stop bit, and enqueue accepted bytes in a bounded ring buffer. On receive overflow, drop the new byte and continue framing; never touch motor-control variables.

- [ ] **Step 3: Implement interrupt-driven transmit state**

Use a bounded transmit queue and transmit one start bit, eight data bits, and one stop bit. `debug_uart_write_byte()` only enqueues data and returns immediately when the queue is full. Keep the TX line high while idle.

- [ ] **Step 4: Add Timer11 vector wrapper**

Expose the Timer11 ISR wrapper in `stc8051u_it.c` through the application interrupt-vector proxy required by C251, reload Timer11, and call `DEBUG_UART_ISR()`. Change `TMR11_Init()` only to configure the software UART timing source and enable the Timer11 interrupt; do not change Timer0/Timer1/Timer4 setup.

- [ ] **Step 5: Register the new source in Keil**

Add `debug_uart.c` to the existing `8051u` group. Keep the header under the existing include search path conventions used by the target.

- [ ] **Step 6: Build the target**

Run:

```bash
export WINEPREFIX=~/.local/share/c251-wine
wine "$WINEPREFIX/drive_c/users/$USER/AppData/Local/Keil_v5/UV4/UV4.exe" -b "$PWD/app/AM32_AI8051U.uvproj" -t AM32 -o /tmp/uv4-am32-build.log
```

Expected: `0 Error(s)` and generated `app/Objects/AM32_AI8051U.hex`. Fix compiler/linker issues before starting Task 2.

- [ ] **Step 7: Commit the module**

```bash
git add app/Mcu/8051u/Inc/debug_uart.h app/Mcu/8051u/Src/debug_uart.c app/Mcu/8051u/Src/stc8051u_it.c app/Mcu/8051u/Src/peripherals.c app/AM32_AI8051U.uvproj
git commit -m "feat: add P3 software debug uart"
```

### Task 2: Add Speed Debug Protocol

**Files:**
- Create: `app/Inc/speed_debug.h`
- Create: `app/Src/speed_debug.c`
- Modify: `app/Src/main.c:486-490`
- Modify: `app/AM32_AI8051U.uvproj:323-363`

**Interfaces:**
- Produces `speed_debug_init(void)` and `speed_debug_poll(void)`.
- Consumes `debug_uart_read_byte()` and `debug_uart_write_byte()`.
- Reads `e_rpm` from `main.h`; writes no motor-control state.

- [ ] **Step 1: Implement bounded line collection**

Collect at most 15 non-CR characters, ignore `LF`, terminate on `CR`, and discard the current line after overflow until the next `CR`. Process no more than 32 bytes per `speed_debug_poll()` call.

- [ ] **Step 2: Implement exact command matching**

Match `RPM?`, `START`, and `STOP` exactly. Respond with `ERR\r\n` for all other complete lines. `START` responds `OK\r\n` and enables periodic output; `STOP` responds `OK\r\n` and disables it.

- [ ] **Step 3: Implement RPM formatting without floating point**

Read `e_rpm` once with interrupts disabled, multiply by 10 using a 32-bit integer, and emit `RPM=<value>\r\n`. Emit `RPM=0\r\n` when `e_rpm` is zero. Use a fixed local character buffer and the byte-wise UART enqueue API.

- [ ] **Step 4: Add 100 ms periodic scheduler**

Use a millisecond counter incremented by the existing 20 kHz main-loop cadence or a bounded poll divider. Do not add another timer interrupt. Once started, emit one RPM line per approximately 100 ms, while still processing incoming commands.

- [ ] **Step 5: Call protocol polling from the main loop**

Call `speed_debug_poll()` once per main-loop iteration after watchdog reload and before other non-critical telemetry work. Keep it outside interrupt handlers.

- [ ] **Step 6: Register the source in Keil and build**

Add `speed_debug.c` to the `Src` group and rerun the C251 build. Expected: `0 Error(s)`; existing overlay and unreachable-code warnings are acceptable only if unchanged from baseline.

- [ ] **Step 7: Commit the protocol**

```bash
git add app/Inc/speed_debug.h app/Src/speed_debug.c app/Src/main.c app/AM32_AI8051U.uvproj
git commit -m "feat: add motor speed debug protocol"
```

### Task 3: Verify Scope and Generated Artifacts

**Files:**
- Verify: `docs/serial-speed-debug-design.md`
- Verify: `app/Mcu/8051u/Src/uart.c`
- Verify: `app/Mcu/8051u/Src/esc_control.c`
- Verify: `app/Objects/AM32_AI8051U.hex`

- [ ] **Step 1: Review the diff**

Run `git diff HEAD~2..HEAD -- app docs/serial-speed-debug-design.md` and confirm UART1 setup, `P1.6/P1.7`, `esc_uart_receive()`, Timer0, and Timer4 were not repurposed.

- [ ] **Step 2: Inspect build log**

Search `/tmp/uv4-am32-build.log` for `0 Error(s)` and confirm the output HEX path exists.

- [ ] **Step 3: Check repository state**

Run `git status --short`; generated Objects/Listings files must remain ignored and no unrelated `project/mdk/` files may be included.

- [ ] **Step 4: Commit any verification-only documentation change if needed**

Only commit a verification documentation change if it is required to record a discovered behavior; do not commit generated outputs.
