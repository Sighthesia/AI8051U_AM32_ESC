# 台架实验固件变体

由 `tools/build_variants.py` 生成，`2026-10-20` 编译。全部 `0 Error(s)`。

每个变体只改一个自变量，烧写时按文件名区分，**不要混用**。

| 变体 | 文件 | 油门/占空比 | 提前角 | code | sha256(前16) |
|---|---|---|---|---|---|
| `base` | `base/AI8051U_BenchRun_base.hex` | 10 %（200/2000） | 15° | 15237 | `1110f8e88ba6d62d` |
| `adv0` | `adv0/AI8051U_BenchRun_adv0.hex` | 10 % | **0°** | 15231 | `733606ba6d5c8845` |
| `adv1` | `adv1/AI8051U_BenchRun_adv1.hex` | 10 % | **7.5°** | 15237 | `a3d0df072c003ca4` |
| `adv3` | `adv3/AI8051U_BenchRun_adv3.hex` | 10 % | **22.5°** | 15237 | `6a1960e2bb66415d` |
| `thr15` | `thr15/AI8051U_BenchRun_thr15.hex` | **14.9 %**（298/2000） | 15° | 15255 | `82cc94115cf120bb` |
| `thr20` | `thr20/AI8051U_BenchRun_thr20.hex` | **20 %**（400/2000） | 15° | 15255 | `ee86ee8b36b71b4a` |

`base` 与改动前的镜像行为完全相同，作为对照组。

## 宏已确认进入镜像（不是"以为编译了"）

只看 code 大小不足为凭：`adv1` 和 `base` 都是 15237。因此逐个变体与 `base`
做了镜像字节比对：

| 对比 | 差异字节 | 位置与含义 |
|---|---|---|
| `adv1` vs `base` | **2** | `FF1C54` 和 `FF1DCE`，值 `02 → 01` |
| `adv3` vs `base` | **2** | 同上，值 `02 → 03` |
| `adv1` vs `adv3` | **2** | 同上，值 `01 → 03` |

- `FF1C54` 落在 `benchSettingsMatch` 内（`FF1BAD` + `0x17C`）；
- `FF1DCE` 是 `directAppBenchEnsureSettings` 的写入路径。
- 两处正好对应"比对一次、写入一次"，值就是 `BENCH_ADVANCE_LEVEL`。

`adv0` 与 `base` 差异较多（9115 字节），因为 `advance_level=0` 时 C251 把
`!= 0` 优化成 `TEST`，函数长度变化 6 字节，后续地址整体平移。这属于编译器
行为，不是宏没生效。

`thr15` vs `thr20` 共 11 处差异，值完全对得上：

| 观察值 | 含义 |
|---|---|
| `0x2C → 0x90` | `300 → 400`，即 `BENCH_DUTY_CEILING` |
| `0x40 → 0xA7` | `320 → 423`，即 `DIRECT_APP_BENCH_THROTTLE` |

两个常量都以 16 位小端存放，高字节同为 `0x01`，所以只有低字节变化。

## 烧写后必须先验证占空比

宏生效 ≠ 运行行为生效。EEPROM 里若已有旧配置，第一次上电会重写；
但**烧写方式**（是否覆盖 EEPROM 区）会决定它是否真的重写。

所以每个变体烧完，先用示波器看 **C4（INHA）高电平宽度**：

| 变体 | 期望高电平 | 期望占空比 |
|---|---|---|
| `base` / `adv*` | 4.18 µs | 10.0 % |
| `thr15` | 6.2 µs | 14.9 % |
| `thr20` | 8.3 µs | 20.0 % |

- 若 `thr20` 烧完仍是 4.18 µs → **宏或 EEPROM 没生效**，此时任何"无改善"
  都是假阴性，不能作为结论；
- 若 `adv*` 之间占空比相同（应当相同），但抖动表现不同 → 提前角起作用；
- 若 `adv*` 之间抖动表现也完全相同 → 提前角不是原因。

提前角变体无法从 PWM 波形直接读出，只能靠**抖动表现**区分，所以
`adv0`/`adv1`/`adv3` 必须分别烧写、分别记录，不能凭印象。

## 安全

- 全部变体仍**没有过流保护**，5 A / 1 A 限流电源是唯一保护；
- `thr15` / `thr20` 的电流会明显高于 420 mA，**看着电流表上电**；
- 电机必须无桨；
- 实验完恢复 `base`，或直接烧回默认 `BenchRun`。

## 重新生成

```fish
cd firmware/DirectApp
python3 tools/build_variants.py            # 全部
python3 tools/build_variants.py adv0 adv3  # 指定
```

脚本会临时修改 `AI8051U_DirectApp.uvproj` 的 BenchRun Define 字段，
结束时（含失败）自动还原。
