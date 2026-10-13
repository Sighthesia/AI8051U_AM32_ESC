# 2026-10-13 `@1 gate on` 单次抓取证据

## 结论

`@1 gate on` 在 power-bringup 镜像上返回 `ERR node=1 nf=0 gate=0`。
原因是 `driverEnable()` 在 `SETB P3.5` 之后**紧接一条指令**就回读
`MOV C,P3.5`，读回 0（引脚此刻电学上已经是 4.8 V），于是立即
`driverDisable()`。

## 采集条件

- 示波器：Siglent SDS824X HD `192.168.10.2:5025`，`CHDR OFF`
- 探头：C1=HOC(P0.x)、C2=LOA、C3=nFAULT(P3.3)、C4=ENABLE(P3.5)
- 时基 `TDIV 1MS`、`TRMD SINGLE`（**不发 ARM**）、触发 `C4` 上升沿 `2.5 V`
- 采样：1,000,000 点 / 10 ms → `dt = 10 ns`，触发点在第 500,000 点
- 通道量程：全部 `1V/div`（C3/C4 为 2V/div，见下）

## 实测数据

| 通道 | 结果 |
| --- | --- |
| C4 ENABLE | `0 → 4.94 V` 只用 1 个采样（10 ns，强推挽），稳定 4.56–4.63 V **300 ns**，再 1 个采样内被拉回 0 |
| C3 nFAULT | 全程 4.562–4.750 V，**10 ms 内无任何下跌** |
| C1 HOC | 全程 ≈0 V（门未放行） |
| C2 LOA | 全程 ≈0 V |

`2026-10-13-gate-on-enable-pulse.csv` 是该帧 500,000±95 采样的完整点位。

## 排除的路径

- **tWAKE 复检路径**：该路径要先成功拉高 ENABLE 并保持 5 ms，脉冲宽度会
  是毫秒级；实测 300 ns，且 nFAULT 全程没有下跌，`driverFaultPresent()`
  不可能返回 1 → 排除。
- **nFAULT 真实故障**：C3 全程高 → 排除。
- **P3.5 数字输入缓冲被关**：`GPIO_Mode_IN_REST` 整口 `P3IE |= 0xFF`，
  输出模式宏不动 `PnIE` → P3.5 的输入缓冲是开的 → 排除。
- **P3.5 被 T1 复用**：`TMR1_Init()` 用 `TMOD |= 0x10`（C/T=0，内部定时），
  不是外部计数也不是门控 → 排除。
- **硬件（引脚/走线/驱动器）**：引脚能驱动到 4.94 V，nFAULT 正常拉高，
  LED1 之外无异常 → 硬件正常。

## 原始数据

- `single01_C4.bin`、`single01_C3.bin`：1,000,000 字节 8-bit 原始码流。
  解码：`OFST=0` 时 `volts = signed(code) * VDIV / 32`，
  `signed = code-256 if code > 127 else code`（**注意 0xFF 是 −1 码，不是满量程**）。

## 复现

```text
CHDR OFF
TDIV 1MS
TRSE EDGE,SR,C4,HT,OFF
C4:TRSL POS
C4:TRLV 2.5          # 回读必须为 2.50E+00
TRMD SINGLE          # 绝对不要发 ARM
# 确认 SAST? = Ready
@1 gate on
# 轮询 SAST? 直到 Stop
WFSU SP,1,NP,0,FP,0  # 每个通道下载前都要重发
C4:WF? DAT2          # DAT2 先，DESC 后
```
