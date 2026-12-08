# AI8051U AM32 ESC

把 [AM32](https://github.com/am32-firmware/AM32) 移植到 AI8051U（STC 8051 / C251，
40 MHz），并实现一条自研 ESC Bus：飞控经 UART 以 1 kHz 下发六路油门、按轮询回传
遥测，支持在线读写参数（CRC16 帧、单扇区 IAP 持久化）。

**状态：已归档（ARCHIVED）。** 起转链路已打通，但运行中抖动无法收敛，抖动期间的
错误换相电流烧毁过一片 DRV8320H 栅驱；该路线停止投入，本仓仅作记录。

## 结论与排查记录

`docs/ESC_BUS_STARTUP_BRINGUP.md` 记录了完整过程，含：

- 已修复的十余处集成缺陷（ISR 频率、EEPROM 设置与节点地址、占空比钳位、桥臂使能、
  遥测对换相的干扰等）及每一处的二值判据；
- 已确认的死胡同（不要重复试）；
- 一次栅驱烧毁的安全事故与由此产生的台架规则；
- 独立分析给出的三条根因与最小修复建议。

## 目录

| 路径 | 内容 |
|---|---|
| `firmware/` | Direct App 固件（Keil C251 工程、AM32 内核、ESC Bus 协议栈） |
| `firmware/DirectApp/tools/` | 构建、烧录、静态校验、变体归档工具 |
| `tools/escbus/` | 协议实现（C）、宿主机测试、参数工具、台架驱动脚本 |
| `docs/` | 协议规范、移植踩坑、烧录、起转排查 |
| `ref/` | 只读参考（上游 AM32、SDK），不入版本库 |

## 许可

GPL-3.0（AM32 派生）。见 `LICENSE` 与 `firmware/LICENSE`。
