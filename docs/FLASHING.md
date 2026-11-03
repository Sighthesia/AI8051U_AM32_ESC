# 烧录：用 stcgal 通过 UART ISP 写 AI8051U

本工程的烧录**不用 STC-ISP**。STC-ISP 是 Windows GUI，它的 EEPROM 区选项
在本板上有已知的破坏性后果（§5）。改用随仓库携带的 `stcgal`，一条命令完成。

工具位置：`tools/flash/`。依赖已 vendored 进 `tools/flash/vendor/`，
**不需要 pip install、不需要虚拟环境、不需要联网**，任何装了 Python 3 的机器
都能直接跑。

---

## 1. 命令

### 自检（不接板，先确认工具完好）

```fish
python3 tools/flash/stcgal_flash.py --selftest
```

### 看有哪些镜像

```fish
python3 tools/flash/stcgal_flash.py --list
```

| 名称 | 行为 |
|---|---|
| `base` | **台架镜像**：10 % 油门、起转、闭环、永不停机。会真正驱动电桥 |
| `base_diag` | 同上 + P3.1 每秒一行状态，用于起转失败排查 |
| `directapp` | 默认安全镜像：永不使能驱动器，只有 P4.1 心跳灯 |

### 干跑（校验镜像并打印命令，不写芯片）

```fish
python3 tools/flash/stcgal_flash.py --image base
```

### 真正烧录

```fish
python3 tools/flash/stcgal_flash.py --image base --run
```

跑起来后终端会停在 `Waiting for MCU, please cycle power`，
**此时给板上电**（这块板没有复位引脚，ISP 只在复位时进入）。
脚本先做一次只读探测，再执行写入。

### 换串口 / 降波特率

```fish
python3 tools/flash/stcgal_flash.py --image base --run --port /dev/ttyUSB1
python3 tools/flash/stcgal_flash.py --image base --run --baud 57600   # 再不行 19200
```

### 只想探测芯片（只读，绝不碰 flash）

```fish
python3 tools/flash/stcgal_flash.py --run
```

---

## 2. 底层命令（脚本就是替你拼这些）

```fish
# 探测
python3 -m stcgal -P stc8d -D -p /dev/ttyUSB0 -t 24000

# 烧录
python3 -m stcgal -P stc8d -p /dev/ttyUSB0 -t 24000 -b 115200 --skip-options \
    firmware/DirectApp/bench-variants/base/AI8051U_BenchRun_base.hex
```

手动执行时需要 `PYTHONPATH=tools/flash/vendor`，否则会用到系统里没打过补丁的
stcgal。**用 `tools/flash/stcgal_flash.py` 就不用管这个。**

### 三个参数为什么不可省

| 参数 | 理由 |
|---|---|
| `-P stc8d` | AI8051U 走 STC8D（MCS-251）协议栈 |
| `-t 24000` | 芯片状态包报 `calibrated clock = 0xFFFFFFFF`（未校准），不给 trim 值 stcgal 直接中止。24000 只用于编程期间；固件启动后用 `CHIPID18/24` 自行校准 HIRC 到 40 MHz |
| `--skip-options` | **不写选项字节**。见 §5 |

**不要**加 `-a`（板上无复位引脚，`--autoreset` 无效）、
**不要**加 `-e`（`--erase` 会擦掉全部 64 KB）。

---

## 3. 接线（U4 = ESC1，U8 = ESC2）

| 排针 | 网络 | 适配器 |
|---|---|---|
| 2 | GND | GND |
| 3 | RXD（P3.0，QFN48 pin 6） | 适配器 **TX** |
| 4 | TXD（P3.1，QFN48 pin 8） | 适配器 **RX** |
| 1 | 5V | **留空，不要接** |

- MCU 是 5 V 逻辑：适配器 RX 需 5 V 耐压（或加分压）
- ISP 需要双向通信，所以 TX/RX 都要接
- **CN3（P1.6/P1.7）不能用于 ISP**

---

## 4. 烧录前检查

1. **电机断开、无桨**，母线不接（`base`/`base_diag` 会真的转）
2. 首次上电先用 `directapp` 安全镜像验证心跳灯
3. 台架镜像唯一保护是限流电源，**没有过流/堵转/低压保护**
4. 手边能随时断电

烧完的预期（`base`）：三声上电蜂鸣（200 ms/声）→ 三声解锁音（100 ms/声，
音调不同）→ 开环起转 → P4.1 状态灯 1 Hz。

---

## 5. 为什么不用 STC-ISP 开 EEPROM 区

这一条是本文件的重点，因为它已经踩过一次。

### 5.1 固件对 EEPROM 的硬要求

`firmware/Inc/targets.h` 把设置页钉在：

```c
#define EEPROM_START_ADD      (uint32_t)0xFFF800
#define EEPROM_RESERVED_SIZE  512
```

`firmware/Mcu/8051u/Src/eeprom.c` 的 `eeprom_range_ok()` 拒绝任何
`< 0xFFF800` 的写入；链接器保留 `0xFFF800–0xFFFFFF` 整段。

### 5.2 出厂的 EEPROM 区不覆盖它

芯片出厂 `program_eeprom_split = 65024`，即 EEPROM 区是
`0xFFFE00–0xFFFFFF`（512 B）。也就是说 **`0xFFF800` 在程序区里**，
固件的 IAP 擦除会被硬件拒绝。

### 5.3 用 STC-ISP 改 EEPROM 区会发生什么

把 EEPROM 区设成 2K（`0xFFF800–0xFFFFFF`）会让
`program_eeprom_split = 63488`。但：

- **`eeprom_erase_enabled` 出厂为 `True`**，意味着**每次下载都会擦掉整个
  EEPROM 区**——正好是固件自己的设置页
- 更关键的是：姊妹工程 `AI8051U_AM32_ESC_DirectAPP` 在 2026-10-25 做过同样的
  选项写入，回读得到 `msr = fd bf ff f5 f8` 而不是期望的 `fd bf 3e f5 f8`
  ——**byte 2 被写成了 `FF`**，尽管 stcgal 只改 byte 0 和 byte 4。
  **芯片随后不再启动**，直到把出厂值写回
  （`-o program_eeprom_split=65024 -o eeprom_erase_enabled=True
  -o low_voltage_reset=True -o low_voltage_threshold=1`）才恢复。
- 结论：**AI8051U 的选项字节布局与 STC8D 的解码不一致**，其含义未经验证。

### 5.4 所以

- **每次烧录都带 `--skip-options`**，选项字节保持出厂状态
- 不要用 STC-ISP 手动改 EEPROM 区
- 如果确实需要更大的设置区，那属于要单独验证的改动，不是烧录步骤

### 5.5 那 `base` 还能跑吗

能。`directAppBenchEnsureSettings()`（`firmware/Src/bench_run.c:1101`）
会先读一次设置页：

- 读到合法且匹配本构建的块 → 直接用，**不写 flash**
- 读到空白 → 尝试写；写失败（IAP 被拒）则返回 0，
  固件退回安全待机（**没有蜂鸣、没有转动**，只有心跳灯）

所以「烧完没反应」有两个可能：IAP 被拒，或者别的问题。
用 `base_diag` 镜像可以直接分辨——它会在 P3.1 打印
`stage=eeprom_read` / `stage=eeprom_ready`，卡在 `eeprom_read`
就是 IAP 被拒。

**先确认现象，再决定要不要动 EEPROM 区。** 不要靠改选项字节来「试试看」。

---

## 6. 工具的可移植性

```
tools/flash/
├── stcgal_flash.py          # 入口
└── vendor/
    ├── stcgal/              # 1.10 + 4 处 AI8051U 补丁（MIT）
    ├── tqdm/                # 4.70.1（MPL-2.0/MIT）
    ├── serial/              # pyserial 3.5（BSD-3）
    └── README.md            # 补丁清单与升级方法
```

脚本每次运行都会重新校验那 4 处补丁（模型条目、自动协议识别、
UNKNOWN 回退、`--skip-options`），缺任何一处就拒绝烧录——
半个 vendor 树不可能悄悄烧出错误的镜像。

`--selftest` 还会校验镜像本身：HEX-386 type-04 记录、基址 `0xFF0000`、
复位向量是 `LJMP`、末字节低于 `0xFFF800`、按 512 B 补齐的写入块数。
负向验证过：去掉 type-04、追加一条落在 `0xFFF800` 的记录、故意写坏校验和，
三种都会 FAIL 并拒绝继续。

参考：https://github.com/grigorig/stcgal （issue #117 仍未合并）
