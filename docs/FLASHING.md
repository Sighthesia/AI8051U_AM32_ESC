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
| `release` | **通用部署镜像**：整机固件，节点地址来自 `0xFFFA00` 的 ESCN 记录 |
| `node1` … `node6` | **按节点部署镜像**：整机固件，`ESCBUS_FIXED_NODE` 编译期固定地址 |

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

### 烧录部署镜像

```fish
python3 tools/flash/stcgal_flash.py --image node3            # 干跑，校验镜像
python3 tools/flash/stcgal_flash.py --image node3 --run      # 真正烧录第 3 号节点
```

节点镜像在 `firmware/release/nodeN/bootapp_nodeN.hex`，通用镜像在
`firmware/BootApp/release/bootapp.hex`，两者都由
`python3 firmware/Bootloader/tools/build_release_images.py [--node N]` 生成，
同目录下的 `SHA256SUMS` / `provenance.json` 记录哈希与代码尺寸。

---

## 1.1 镜像布局：整机固件在 0xFF0000，EEPROM 区 0 K

**部署镜像就是全部固件**：没有 loader、没有启动窗口、没有 manifest 页，
也没有合并镜像。它链接在 `0xFF0000`，复位向量 `LJMP` 在 `0xFF0000`，
中断向量从 `0xFF0003` 开始，最高字节必须低于设置页 `0xFFF800`。

下载选项必须同时满足：

| 选项 | 值 | 原因 |
|---|---|---|
| EEPROM 区 | **0 K** | 设置页是 `firmware/Inc/targets.h` 里的绝对地址 `0xFFF800`，只有「全部 64 KB 都是程序区」时 IAP 寻址才是绝对地址（§5） |
| IRC 频率 | **40.000 MHz** | 固件按 40 MHz 算 PWM / 波特率 / 延时，并在启动时用 `CHIPID18/24` 校准到该频率 |
| 代码区 | `0xFF0000` 起 | 与链接地址一致 |

### 为什么 0xFF5000 布局没有了

旧布局把应用当作「EEPROM 数据区里的镜像」放在 `0xFF5000`，loader 在前
20 KiB。这个前提在这颗片子上不成立：

- EEPROM 区设 44 K 时程序区只剩 **20 KiB**，芯片偏移 20480 就是边界；
  `stcgal` 正好在第 20480 字节失败（20480/63000 = 32.5 %）。
- 随仓库携带的 stcgal 模型写得很直接：`CODE starts at 0xFF0000, EEPROM
  starts at 0xFE0000`。
- 硬件表现：loader 跑起来了（灯亮），但从不交接；应用从不启动（没有 AM32
  启动音，`firmware/Src/main.c` 里的 `playStartupTune()` 是无条件的），
  也没有节点回应维护帧。

所以 loader 从部署镜像里去掉：应用就是全部固件，EEPROM 区 0 K。loader 源码
仍留在 `firmware/Bootloader/`（tag `archive/bootloader-2026-11`），不再构建、
不再部署。

---

## 2. 底层命令（脚本就是替你拼这些）

```fish
# 探测
python3 -m stcgal -P stc8d -D -p /dev/ttyUSB0 -t 24000

# 烧录
python3 -m stcgal -P stc8d -p /dev/ttyUSB0 -t 24000 -b 230400 --skip-options \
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

## 5. EEPROM 区必须设为 0

**硬件实测结论：下载时 EEPROM 区设为「0」时固件正常；一旦分配 EEPROM 区，
设置页写入失败、固件上电卡死。**

### 5.1 固件的假设

`firmware/Inc/targets.h` 把设置页钉在绝对地址 `0xFFF800`：

```c
#define EEPROM_START_ADD      (uint32_t)0xFFF800
#define EEPROM_RESERVED_SIZE  512
```

`firmware/Mcu/8051u/Src/eeprom.c` 的 `eeprom_range_ok()` 拒绝任何
`< 0xFFF800` 的写入，`iap_set_address()` 把这个**绝对**地址直接送进
`IAP_ADDRE/ADDRH/ADDRL`，`read_flash_bin()` 也从同一个绝对地址 `memcpy` 读。

这条路径只有在 **EEPROM 区为 0 字节、整个 64 KB 都是程序区** 时才成立：
此时 IAP 寻址的就是绝对代码地址。

### 5.2 分配了 EEPROM 区会怎样

手册 21.4.1 规定：一旦存在 EEPROM 区，`IAP_ADDRE/ADDRH/ADDRL` 里要放的是
**区内偏移**，而不是绝对地址。此时：

- 写 `0xFFF800` 会被判越界（它在程序区，不在 EEPROM 区内）
- 擦除与写入失败，`saveEEpromSettings()` 返回 0
- `directAppBenchEnsureSettings()` 的校验失败，`bench_ready = 0`
- 固件退回安全待机：**三声蜂鸣后不转，P4.1 不亮**

现象与「固件卡死」无法区分，这也是本文件要写清这一条的原因。

### 5.3 踩过的两个坑

1. **曾试图用区内偏移修这个问题**（`offset = absolute - EEPROM_START_ADD`），
   但那只是把写入搬到 EEPROM 区基址，而 `read_flash_bin()` 仍读绝对地址
   ——写一处、验另一处，永远校验失败。而且本板配置是「无 EEPROM 区」，
   根本没有「区」可以相对。
   **正确做法是保持绝对地址不变，把 EEPROM 区设为 0。**
   静态检查 `IAP write and flash read use the same address space` 会拒绝
   两者不一致的写法。

2. **用 stc-isp 写选项字节本身是危险操作**。姊妹工程
   `AI8051U_AM32_ESC_DirectAPP` 在 2026-10-25 写入后回读得到
   `msr = fd bf ff f5 f8` 而不是期望的 `fd bf 3e f5 f8`：**byte 2 被写成
   `FF`**，尽管 stcgal 只改 byte 0 和 byte 4，**芯片随后不再启动**，直到写回
   出厂值才恢复。AI8051U 的选项字节布局与 STC8D 解码不一致，含义未验证。

   因此**不要用 stc-isp 或 `-o` 去「试试看」改选项字节**。EEPROM 区设为 0
   是这套固件要求的配置，应当由板子的既定下载流程保证，而不是每次烧录临时改。

### 5.4 烧录时的规则

- **每次烧录带 `--skip-options`**（`stcgal_flash.py` 已内置），选项字节不被改写
- `--skip-options` 只在芯片**本来就是**「EEPROM 区 0 K / IRC 40.000 MHz」时
  有效：它不改选项字节，只是不碰它们
- 烧前确认芯片的 EEPROM 区是 **0**；已分配过 EEPROM 区的芯片，先恢复为 0
- 不要在烧录步骤里混淆两件事：`--skip-options` 是「不碰选项字节」，
  EEPROM 区 = 0 是「板子本来的配置」，两者互不替代

### 5.5 判断「烧完不转」是哪一步

`directAppBenchInit()` 会用 P4.1 闪一个**状态码**（120 ms 亮 / 120 ms 灭）：

| 闪几次 | 含义 |
|---|---|
| 1 | `input < 47`，油门映射没到启动带 |
| 2 | `!armed`，被守卫清了 |
| 3 | `!running`，`startMotor()` 没被调用 |
| 4 | `running`，在换相（若转子仍不动，问题在驱动或 PWM 输出） |
| 5 | 驱动唤醒时 nFAULT 就是低，桥臂从未交付 |

设置页写入失败（5.2）不会走到这里——那条路径在 `bench_ready == 0` 时就返回了，
表现为三声蜂鸣后完全无闪、无转。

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
