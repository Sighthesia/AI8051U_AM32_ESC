# 台架实验固件变体

由 `tools/build_variants.py` 生成，全部 `0 Error(s)`。

## 当前镜像（6 个）

| 变体 | 内容 | code | sha256(前16) |
|---|---|---|---|
| `base` | 10 % 油门（对照组，正常转动） | 15451 | `30c058d28ea6c711` |
| `hs45noguard` | 45 % → 10 % → 滑行，**无守卫** | 15780 | `57634303e4abc7d2` |
| `hs45hold` | 45 % → 45 % → 滑行，无守卫 | 15776 | `8fd65caf3b62396b` |
| `hs45coast` | 45 % → 10 % → 滑行，守卫 20 µs | 15827 | `7cb8cdeea65ab92a` |
| `hs45brake` | 45 % → 10 % → 75 % 刹车，守卫 20 µs | 15897 | `d40d48be0b4a75bc` |
| `hs90brake` | 90 % → 10 % → 75 % 刹车，守卫 12 µs | 15897 | `6cde372c7cb4f14d` |

六个镜像 SHA256 全部唯一。`hs45brake` 与 `hs90brake` 的 code 相同（15897）
但参数不同，已逐个核对 `build.txt`：

| 变体 | THROTTLE | HIGH | LOW | 守卫 |
|---|---|---|---|---|
| `hs45noguard` | 930 | 900 | 200 | 关 |
| `hs45hold` | 930 | 900 | **900** | 关 |
| `hs45coast` | 930 | 900 | 200 | 20 µs |
| `hs45brake` | 930 | 900 | 200 | 20 µs（刹车 1500） |
| `hs90brake` | 1844 | 1800 | 200 | 12 µs（刹车 1500） |

## 已退役的变体

以下变体**不再默认编译**，镜像也已从本目录删除（它们由旧源码构建，
留着容易误烧并张冠李戴）。定义仍保留在 `tools/build_variants.py` 里，
需要复现时显式指定名字即可：`python3 tools/build_variants.py adv0`

| 变体 | 退役原因 |
|---|---|
| `adv0` `adv1` `adv3` | 提前角 4 个值全部实测无效果（BENCHRUN.md §7.10） |
| `thr15` `thr20` | 20 % 区间已知触发 nFAULT，改由 profile 模式覆盖 |
| `d225`–`d375` | 10–20 % 细扫，已被 profile 取代 |
| `ss10hold` `ss15hold` `ss20` `ss20s10` | 软启动自检已完成，起转/运行分离已并入 profile |
| `sweep` `sweepfast` | 粗扫被 profile 取代 |

## 编译

```fish
cd firmware/DirectApp
python3 tools/build_variants.py                 # 只编译上面 4 个活跃变体
python3 tools/build_variants.py base hs45coast  # 指定变体
python3 tools/build_variants.py adv0            # 复现已退役变体
```

不带参数时会**自动删除**已退役变体的目录，避免旧镜像堆积。
脚本会临时修改 `.uvproj` 的 Define，结束或失败时自动还原。

## 烧写后先确认的事

| 现象 | 含义 |
|---|---|
| 上电后灯按位闪 1/2/3/4/5 下 | 上次复位原因（外部/取指/软件/看门狗/低压） |
| **慢闪 5 次后熄灭** | 驱动拒绝使能（nFAULT 唤醒时即低） |
| 三声上电音 + 解锁音 + 起转 | 正常 |

详细灯码见 `BENCHRUN.md` §7.14 / §7.15。

## 历史实测结论（镜像已删，结论保留）

| 占空比 | 结果 |
|---|---|
| 10 % | 起转后约 1.8 s 抖动，之后自行恢复 |
| 11.2 – 15 % | 一次连续转动 |
| 20 % | 大概率直接堵转，nFAULT 被拉低 |

**非单调**：不是"越大越好"。提前角 4 个取值全部实测无效果。
