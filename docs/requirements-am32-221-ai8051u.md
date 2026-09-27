# 需求：AM32 2.21 固件 + Bootloader 移植到 AI8051U（双路 BLDC 电调）

> 依据网表 `docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel` 与参考工程
> `docs/ref/Icey7122_AM32_AI8051U`（AM32 2.18 移植 + Bootloader v12）
> 与上游 `docs/ref/AM32`（2.21）/ `docs/ref/AM32-bootloader`（v19）。

## 1. 硬件事实（网表权威）

目标板：五寸六旋翼双路 BLDC 电调，**两颗** AI8051U-34K64-QFN48（U1 / U5），
两路 DRV8320HR 栅极驱动，INA180 电流采样，SCT2600 + TPS5450 电源，
**40MHz 晶振**（X1/X2），双 MCU **并联在同一条控制串口总线上**。

### 1.1 U1 引脚映射（U5 除 UART/ISP 排针外完全一致）

| Pad | 引脚 | 网络 | 功能 |
| --- | --- | --- | --- |
| 3 | P1.6 | `$1N151` ←R1 100Ω← `CTRL_RX` | **控制串口 RX（共享总线）** |
| 4 | P1.7 | `$1N152` ←R2 33Ω← D1(BAT54)← `CTRL_TX` | **控制串口 TX（共享总线）** |
| 6 | P3.0 | `RXD_1` → U4.3 | UART1 RX（ISP 4Pin 排针） |
| 8 | P3.1 | `TXD_1` → U4.4 | UART1 TX（ISP 4Pin 排针） |
| 10 | P3.3 | `nFAULT_1` | DRV8320 nFAULT |
| 12 | P3.5 | `ENABLE_1` | DRV8320 EN |
| 15 | P5.6 | `OSC_OUT_1` | 40MHz 晶振输出 |
| 16 | P5.7 | `OSC_IN_1` | 40MHz 晶振输入 |
| 17 / 49 | GND / EP | `GND` | 地 |
| 24 | P5.0 | `C_BMEF_1` | C 相 BEMF |
| 25 | P5.1 | `B_BMEF_1` | B 相 BEMF |
| 29 | UCAP | `$1N91` | 内部电容 |
| 30 | P4.5 | `V_NEUTRAL_1` | BEMF 虚拟中点 |
| 31 | P4.1 | `CMP_O_1` | 比较器合并输出 → LED1 |
| 32 | P4.6 | `A_BMEF_1` | A 相 BEMF |
| 34 | P0.6 | `ADC_I_1` | 电流采样（INA180，ADC14） |
| 35–40 | P0.5…P0.0 | `CIN_L`…`AIN_H` | 三相互补 PWM |
| 41 | VCC | `5V` | |
| 43 | P1.0 | `ADC_VBUS_1` | 电压采样（ADC0） |

其余引脚（P1.1–P1.5、P1.7 除外、P2.0–P2.7、P3.2/P3.4/P3.6/P3.7、P4.0/P4.2/P4.3、
P0.7、P5.2–P5.5）在网表中**全部悬空**。

### 1.2 串口广播拓扑

```
                 ┌── R1 100Ω ── U1.3 (P1.6) RX
CN3.2 CTRL_RX ───┤
                 └── R3 100Ω ── U5.3 (P1.6) RX

                 ┌── D1 BAT54 ── R2 33Ω ── U1.4 (P1.7) TX
CN3.1 CTRL_TX ───┤
                 └── D6 BAT54 ── R27 33Ω ── U5.4 (P1.7) TX
```

- **采用「不做广播特调、仅靠电阻跳线隔离」策略**：协议层不因双 MCU 在同一总线上
  而做任何特殊处理，沿用标准 AM32 行为。
- Bootloader **单线**：只用 P1.6 做收发方向切换，19200 8N1（兼容上游 AM32
  Bootloader 协议与 Esc Configurator）。P1.7 在 Bootloader 阶段不驱动。

## 2. 已确认决策

| # | 决策 |
| --- | --- |
| D1 | **纯串口控制**。网表无任何 DShot/PWM 油门输入引脚，AM32 原生 `input.c` 的 DShot/PWM/串行 PWM 通道全部作废；节流值唯一来源为控制串口。 |
| D2 | Bootloader **单线**收发，仅 P1.6，19200 8N1。 |
| D3 | **不对广播做协议特调**，仅依赖 100Ω/33Ω 电阻隔离。为兼容 Esc Configurator，沿用标准 AM32 Bootloader 协议。 |
| D4 | 交付范围：**固件升 2.21 + 独立 Bootloader 工程**。 |
| D5 | Seekfree 库**用作通用驱动库**（flash 烧写等），沿用 `Icey7122_AM32_AI8051U` 所用方案（`stc8051u_32bit.h` + IAP 直写），不强行用 zf_driver 重写 ESC 关键外设。 |

## 3. 验收标准

### 3.1 固件 `app/`
- [ ] `app/Inc/version.h` → `VERSION_MINOR 21`、`EEPROM_VERSION 4`
- [ ] 上游 2.21 全部逻辑移植到位（EEPROM v4 布局、ramp/刹车/电流 PID/绝对低压截止/
      `PROCESS_ADC_FLAG` 节拍/`POLLING_MODE_THRESHOLD`/`temp_comp_pwm` 等）
- [ ] 油门唯一来源为串口；`USE_SERIAL_TELEMETRY` 复用同一 UART（P1.6/P1.7）
- [ ] 引脚定义与 §1.1 逐条一致
- [ ] Keil C251 构建 `0 Error(s)`

### 3.2 Bootloader `bootloader/`
- [ ] 新建独立 Keil C251 工程，编译 `0 Error(s)`
- [ ] `BOOTLOADER_VERSION 19`
- [ ] Flash 布局：64KB，`FIRMWARE_RELATIVE_START 0x1000`，`EEPROM_START_ADD = 0xFF0000+0xF800`
- [ ] devinfo 页 magic `0x5925e3da` / `0x4eb863d9`，`PIN_CODE = 0x16`（P1.6），
      `FLASH_SIZE_CODE = 0x35`（64KB）
- [ ] 单线 P1.6，19200 8N1，标准 AM32 Bootloader 命令集
- [ ] 能跳转至 `0xFF0000+0x1000` 应用

### 3.3 仓库卫生
- [ ] `app/Objects/`、`app/Listings/`、`bootloader/Objects|Listings/` 不入库
- [ ] 新增 `.c` 全部登记进对应 `.uvproj`
- [ ] 每个阶段一次 conventional commit

## 4. 关键实现注意

1. **`P1.6 = UART4 RXD4` / `P1.7 = UART4 TXD4`**（STC8051U 4 串口映射：
   UART1=P3.0/P3.1、UART2=P3.6/P3.7、UART3=P2.2/P2.3、UART4=P1.6/P1.7）。
   现有 `UART1_Init()` 里 `P_SW1 |= 0x80`（S1_S1/S1_S0 = UART1 引脚切换）需按
   实际 UART4 使能方式核对。
2. 2.21 `main.c` 的死区设置走 `#ifdef WCH`，需补 `#ifdef STC PWMA_DTR |= dead_time_override;`。
3. 2.21 新增 `ntc_tables.h` / `USE_NTC`，AI8051U 无外部 NTC，默认不启用。
4. 2.21 `checkDeviceInfo()` 读 devinfo 页，magic 不符则复位进 Bootloader。
5. 8 位 `degrees_celsius` → `volatile int16_t`；`eepromBuffer` 定义位置
   从 `eeprom.c` 收敛到 `main.c`（上游布局）。
