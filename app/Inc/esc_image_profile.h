/*
 * esc_image_profile.h —— 固件镜像 profile（唯一开关来源）
 *
 * 上游蓝本：docs/ref/AM32/Inc/targets.h（本文件是本工程新增的移植层设施）
 *
 * ------------------------------------------------------------------ *
 * 为什么存在
 *
 * 改代码前先读设计书。动机很简单：本工程历史上把「出厂镜像」和
 * 「诊断镜像」混在同一份 targets.h 里，靠脚本临时 sed 改开关、
 * 构建完再 sed 回来。那套做法有三个真实问题：
 *
 *   1. 出厂镜像里带着调试控制台（ESC_DEBUG_UART_ENABLE=1）。控制台与
 *      飞控 KISS 帧**同线**（CN3 / UART1 / P1.6、P1.7），生产固件本来
 *      不该有这个应答口。
 *   2. 每次改 profile 都要靠 `sed` 精确匹配 `#define X  0` 那一行的
 *      两个空格。空格数一变脚本就静默不改，然后你烧进去的是上一次的镜像。
 *   3. 「当前源码树是哪个 profile」这件事**无法从源码看出来** ——
 *      只有跑一次构建才知道。
 *
 * 本文件把这三件事变成一件事：profile 在这里选，派生开关在这里算，
 * `tools/verify-image-profile.py` 静态核对，`tools/build-profile.sh`
 * 负责切换并在退出时恢复 production。
 *
 * ------------------------------------------------------------------ *
 * ⚠⚠ 选profile **只能**通过 tools/build-profile.sh 改本文件
 *
 * 不要用 C251 命令行 -D：`.uvproj` 的 C251 Miscellaneous 里已经有
 * `INTVECTOR(0x0000)`，而本工程实测 C251 命令行不接受 -D 形式的宏定义
 * （试过 `INTVECTOR(0x0000) ESC_NODE_ADDRESS=2`，报 UNKNOWN CONTROL）。
 * 节点地址已经因为同样的原因走 `app/target/{A,B}/esc_node.h` + 各 target
 * 的 IncludePath 首项，profile 不要再引入第二套机制。
 *
 * ------------------------------------------------------------------ *
 * profile 表
 *
 *  profile          控制台 运行时配置 电机测试 阶段信标 隔离串口回路
 *  ---------------  ------ ----------- -------- -------- ------------
 *  production       关     关         关      关      关  ← 唯一入库默认
 *  service          开     开         关      关      关
 *  bench            开     开         **开**  关      关
 *  uart-bringup     关     关         关      关      **开**
 *  uart-bringup-p1  关     关         关      关      **开**
 *  uart-bringup-probe 关   关         关      **开**  **开**
 *  full-bringup     开     开         关      **开**  关
 *  softtest-1       关     关         关      关      **开**
 *  softtest-2       关     关         关      关      **开**
 *  timing           关     关         关      **开**  关
 *
 * （timing 档：信标列是**开**，但它要的不是开机信标，而是 escHeartbeatInit()
 *   把 P3.0/P3.1 配成推挽输出、P3.1 拉高。P3.0 的波形由
 *   ESC_ISR_TIMING_PROBE 决定 —— 高电平只覆盖 tenKhzRoutine()，
 *   用来在示波器上量 20kHz 窗口的占空比。控制台/遥测/电机测试/功率级全关：
 *   量占空比时同一条 UART 上的任何流量都会污染这个数。校准步骤见
 *   docs/bringup/ai8051u-am32-validation.md §3。）
 *
 * 三档的分工：
 *   production —— 装机的固件。只保留 KISS 收帧 + AM32 控制逻辑，
 *     其余诊断与写入路径全部编译掉。
 *   service    —— 现场服务镜像。加回复式 P1.6/P1.7 控制台与运行期节点
 *     配置（`@1 ping` / `@1 status` / `set node`）。**仍然不自动使能功率级、
 *     不开电机测试** —— 上电后电机不会因为一个命令自己转起来。
 *   bench      —— 台架镜像。service + 固定占空比测试命令。它**上电仍然
 *     不使能功率级**（ESC_POWER_STAGE_ENABLE 恒为 0），只有一条合法的
 *     `test run` 在 nFAULT 正常时才会运行期使能。
 *
 * ⚠⚠ **没有任何 profile 会因为上电就让电机转起来。**
 *   ESC_POWER_STAGE_ENABLE 在所有 profile 里都是 0。功率级的每一次使能都
 *   来自运行期的显式调用（escSetPowerStageEnable()，目前只有电机测试路径
 *   调它），不是编译期开关。
 *
 * ⚠ UART/full bring-up profile **不初始化任何 AM32 电机外设**：
 *   ESC_IMAGE_ISOLATED_UART_LOOP=1 时 main() 在 initAfterJump() 之后就地
 *   跑串口回路，永远不返回，不碰 PWM/ADC/比较器/换相定时器。见 main.c。
 * ------------------------------------------------------------------ */
#ifndef INC_ESC_IMAGE_PROFILE_H_
#define INC_ESC_IMAGE_PROFILE_H_

/* ------------------------------------------------------------------ *
 * 1. profile 常量
 * ------------------------------------------------------------------ */
#define ESC_IMAGE_PROFILE_PRODUCTION           0
#define ESC_IMAGE_PROFILE_SERVICE              1
#define ESC_IMAGE_PROFILE_BENCH                2
#define ESC_IMAGE_PROFILE_UART_BRINGUP         3
#define ESC_IMAGE_PROFILE_UART_BRINGUP_P1      4
#define ESC_IMAGE_PROFILE_UART_BRINGUP_PROBE   5
#define ESC_IMAGE_PROFILE_FULL_BRINGUP         6
#define ESC_IMAGE_PROFILE_SOFTTEST_1           7
#define ESC_IMAGE_PROFILE_SOFTTEST_2           8
#define ESC_IMAGE_PROFILE_TIMING               9

/* ------------------------------------------------------------------ *
 * 2. profile 选择器 —— 全工程唯一需要改的一行
 *
 * ⚠ tools/build-profile.sh 只 sed 这一行，格式必须保持：
 *     ^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_<名字>$
 *   tools/verify-image-profile.py 也按同一形状解析并要求入库状态是
 *   PRODUCTION —— 「源码树当前是哪个 profile」由此变成可静态核对的事实。
 *
 * ⚠ 生产必须永远是入库默认值。台架/诊断镜像由脚本临时切进来、拷走 hex
 *   之后恢复，绝不允许留在源码树里（AGENTS.md 记的那个「不显式指定
 *   APP_HEX 就烧进诊断镜像」的坑就是它造成的）。
 * ------------------------------------------------------------------ */
#ifndef ESC_IMAGE_PROFILE
#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION
#endif

/* ------------------------------------------------------------------ *
 * 3. 派生开关 —— 每个 profile 一段，只写「与上一档不同」的项
 *
 * 语义约定（targets.h 里那些 `#ifndef` 兜底块因此是**死代码**，
 * 但故意保留：它们是 targets.h 不依赖本头文件时的最后一道默认值；
 * 「本头文件才是唯一定义点」这条约束由
 * tools/verify-image-profile.py 的 check_targets_unguarded 核对）：
 *
 *   ESC_DEBUG_UART_ENABLE     1 = 编入回复式 P1.6/P1.7 控制台
 *   ESC_RUNTIME_CONFIG_ENABLE 1 = 运行期节点配置写最后一页 Flash
 *   ESC_MOTOR_TEST_ENABLE     1 = 编入固定占空比测试命令
 *   ESC_BRINGUP_LED           1 = P4.1/P3.1 开机阶段信标 + P3.0 心跳
 *   ESC_RESET_DIAG_ENABLE     1 = 软复位前把现场记进 RAM（@1 status 的 rst=）
 *   ESC_BOOT_TRACE            1 = 启动轨迹记进 RAM（@1 status 的 trace=）
 *   ESC_SERIAL_TELEMETRY_ENABLE 1 = 周期遥测（两颗同线会叠加，出厂必须 0）
 *   ESC_POWER_STAGE_ENABLE   1 = 上电自动使能功率级（**所有 profile 都是 0**）
 *
 * ⚠ ESC_POWER_STAGE_ENABLE 在这里没有任何一个 profile 置 1，这是有意的：
 *   见文件头「没有任何 profile 会因为上电就让电机转起来」。
 *
 * ⚠ 本节里**不要**新增任何名字以 `ESC_IMAGE_PROFILE_` 开头的宏。
 *   tools/verify-image-profile.py 把这个前缀当作「profile 常量」的命名空间，
 *   往里塞别的东西会让它把辅助宏当成一个没有对应 case 的 profile。
 * ------------------------------------------------------------------ */
#if ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_PRODUCTION

/* 出厂固件。除 KISS 收帧与 AM32 控制逻辑外，诊断与写入路径全部编译掉。 */
#define ESC_DEBUG_UART_ENABLE        0
#define ESC_RUNTIME_CONFIG_ENABLE    0
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              0
#define ESC_RESET_DIAG_ENABLE        0
#define ESC_BOOT_TRACE               0
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 0
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_SERVICE

/* 现场服务：回复式控制台 + 运行期节点配置。功率级与电机测试仍然关闭。 */
#define ESC_DEBUG_UART_ENABLE        1
#define ESC_RUNTIME_CONFIG_ENABLE    1
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              0
#define ESC_RESET_DIAG_ENABLE        1
#define ESC_BOOT_TRACE               1
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 0
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_BENCH

/* 台架：service + 固定占空比测试命令。ESC_POWER_STAGE_ENABLE 仍是 0。 */
#define ESC_DEBUG_UART_ENABLE        1
#define ESC_RUNTIME_CONFIG_ENABLE    1
#define ESC_MOTOR_TEST_ENABLE        1
#define ESC_BRINGUP_LED              0
#define ESC_RESET_DIAG_ENABLE        1
#define ESC_BOOT_TRACE               1
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 0
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_UART_BRINGUP

/* 硬件 UART1 归位原生 P3.0/P3.1，最小环境。不初始化任何电机外设。 */
#define ESC_DEBUG_UART_ENABLE        0
#define ESC_RUNTIME_CONFIG_ENABLE    0
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              0
#define ESC_RESET_DIAG_ENABLE        0
#define ESC_BOOT_TRACE               0
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 1
#define ESC_UART_BRINGUP             1
#define ESC_UART_BRINGUP_P1          0
#define ESC_UART_RAW_RX_ACK          1
#define ESC_UART_RX_PROBE            0
#define ESC_UART_SOFT_TEST           0
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_UART_BRINGUP_P1

/* 同上，但 UART1 留在 P1.6/P1.7（115200），直接验控制总线那一侧。 */
#define ESC_DEBUG_UART_ENABLE        0
#define ESC_RUNTIME_CONFIG_ENABLE    0
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              0
#define ESC_RESET_DIAG_ENABLE        0
#define ESC_BOOT_TRACE               0
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 1
#define ESC_UART_BRINGUP             1
#define ESC_UART_BRINGUP_P1          1
#define ESC_UART_RAW_RX_ACK          1
#define ESC_UART_RX_PROBE            0
#define ESC_UART_SOFT_TEST           0
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_UART_BRINGUP_PROBE

/* P1.6/P1.7 + P4.1/P3.1 收到字节指示灯（RX 探针）。P3.0/P3.1 此时空闲。 */
#define ESC_DEBUG_UART_ENABLE        0
#define ESC_RUNTIME_CONFIG_ENABLE    0
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              1
#define ESC_RESET_DIAG_ENABLE        0
#define ESC_BOOT_TRACE               0
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 1
#define ESC_UART_BRINGUP             1
#define ESC_UART_BRINGUP_P1          1
#define ESC_UART_RAW_RX_ACK          1
#define ESC_UART_RX_PROBE            1
#define ESC_UART_SOFT_TEST           0
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_FULL_BRINGUP

/* service + 开机阶段信标（P4.1/P3.1）与主循环心跳（P3.0）。
 * ⚠ 本模式下必须拔掉 U4/U8 上的 USB 转串口线，P3.0 是 ISP 的 RX 脚。 */
#define ESC_DEBUG_UART_ENABLE        1
#define ESC_RUNTIME_CONFIG_ENABLE    1
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              1
#define ESC_RESET_DIAG_ENABLE        1
#define ESC_BOOT_TRACE               1
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 0
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_SOFTTEST_1

/* 历史二分镜像，级别 1：最小环境。不初始化任何电机外设、不开 20kHz 循环。
 * ⚠⚠ 软件 UART（TMR3 + INT4）已于 2026-10-03 删除，本镜像现在跑的是
 *   uart_bringup.c 自带的**全轮询硬件 UART1**，名字里的 SOFT 只是为了让
 *   历史日志对得上。见 .skills/bisect-image-must-be-true-subset.md。 */
#define ESC_DEBUG_UART_ENABLE        0
#define ESC_RUNTIME_CONFIG_ENABLE    0
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              0
#define ESC_RESET_DIAG_ENABLE        0
#define ESC_BOOT_TRACE               0
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 1
#define ESC_UART_BRINGUP             0
#define ESC_UART_BRINGUP_P1          0
#define ESC_UART_RAW_RX_ACK          0
#define ESC_UART_RX_PROBE            0
#define ESC_UART_SOFT_TEST           1
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_SOFTTEST_2

/* 级别 2：加上完整外设初始化（initCorePeripherals + enableCorePeripherals
 * + 参数载入 + 自检报告），但仍然不进 AM32 电机主循环。
 *
 * ⚠⚠ 这一档**必须逐行照抄 service 的启动序列**（main.c 里已经这么写了）：
 *   少一步就会被误判成「串口与 20kHz 循环冲突」—— 20kHz 中断一开就
 *   tenKhzRoutine()，而它要读 loadEEpromSettings() 还没填的 eepromBuffer。
 *   测的是脚手架，不是被测代码。教训见
 *   .skills/bisect-image-must-be-true-subset.md。
 *
 * ⚠ 所以这一档的开关**必须与 service 档一致**（控制台 1 / 运行期配置 1 /
 *   复位诊断 1 / 启动轨迹 1）。它是 service 启动序列的真子集，而不是
 *   production 的 —— 历史上二分镜像对标的「默认镜像」就是控制台镜像。
 *   把控制台关掉会让 initCorePeripherals() 少调 debugUartInit()，
 *   那一行正是「二进制镜像」与「生产镜像」之间被对比的那一处。
 *
 * ⚠ softUartTestRun() 走的是 uart_bringup.c 自带的全轮询收发，
 *   **不**调 debug_uartPoll()，所以控制台在这里只贡献 TX 环初始化。 */
#define ESC_DEBUG_UART_ENABLE        1
#define ESC_RUNTIME_CONFIG_ENABLE    1
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              0
#define ESC_RESET_DIAG_ENABLE        1
#define ESC_BOOT_TRACE               1
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 1
#define ESC_UART_BRINGUP             0
#define ESC_UART_BRINGUP_P1          0
#define ESC_UART_RAW_RX_ACK          0
#define ESC_UART_RX_PROBE            0
#define ESC_UART_SOFT_TEST           2
#define ESC_ISR_TIMING_PROBE         0

#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_TIMING

/* 20kHz ISR entry/exit probe.
 *
 * ⚠ ESC_BRINGUP_LED=1 在这一档是**手段**而不是目的：它让 main() 调
 *   escHeartbeatInit()，而那个函数正是把 P3.0/P3.1 配成推挽输出、把 P3.1
 *   拉高（避开 USB 下载模式）的地方。探针直接写 P3.0，所以 P3.0 必须先
 *   是输出态；否则示波器读到的是准双向口的弱上拉，不是 ISR 的脉冲。
 *   开机的阶段信标照样会跑完（约 3.5s），之后 P3.0 才是 20kHz 探针。
 *
 * ⚠⚠ 必须拔掉 U4/U8 上的 USB 转串口线再上电：P3.0 是 ISP 的 RX 脚，
 *   转串口芯片的 TX 也在驱动它，本档把 P3.0 配成推挽输出，两个输出打架。
 *
 * ⚠ 控制台/遥测都关：探针量的是 tenKhzRoutine() 占掉多少 50µs 窗口，
 *   同一条 UART 上任何流量都会污染这个数。功率级与电机测试同样关。 */
#define ESC_DEBUG_UART_ENABLE        0
#define ESC_RUNTIME_CONFIG_ENABLE    0
#define ESC_MOTOR_TEST_ENABLE        0
#define ESC_BRINGUP_LED              1
#define ESC_RESET_DIAG_ENABLE        0
#define ESC_BOOT_TRACE               0
#define ESC_SERIAL_TELEMETRY_ENABLE  0
#define ESC_POWER_STAGE_ENABLE       0
#define ESC_IMAGE_ISOLATED_UART_LOOP 0
#define ESC_ISR_TIMING_PROBE         1

#else

#error "ESC_IMAGE_PROFILE 必须是本文件列出的 profile 常量之一（见文件头表）"

#endif

/* ------------------------------------------------------------------ *
 * 4. 未在「隔离串口」各档里显式声明的开关补齐
 *
 * 上面的隔离档没有逐个写 ESC_UART_*（除非要置 1），这里统一补 0，
 * 免得 targets.h 的 `#ifndef` 兜底块在某个档位下意外生效。
 * ------------------------------------------------------------------ */
#if ESC_IMAGE_ISOLATED_UART_LOOP
#ifndef ESC_UART_BRINGUP
#define ESC_UART_BRINGUP  0
#endif
#ifndef ESC_UART_BRINGUP_P1
#define ESC_UART_BRINGUP_P1  0
#endif
#ifndef ESC_UART_RAW_RX_ACK
#define ESC_UART_RAW_RX_ACK  0
#endif
#ifndef ESC_UART_RX_PROBE
#define ESC_UART_RX_PROBE  0
#endif
#ifndef ESC_UART_SOFT_TEST
#define ESC_UART_SOFT_TEST  0
#endif
#endif

/* 非隔离档：这些开关必须全为 0，否则 main() 会同时编进「隔离串口回路」
 * 和「AM32 电机外设」两条路径 —— 契约要求任何 profile 都不许这样。 */
#if !ESC_IMAGE_ISOLATED_UART_LOOP
#undef  ESC_UART_BRINGUP
#undef  ESC_UART_BRINGUP_P1
#undef  ESC_UART_RAW_RX_ACK
#undef  ESC_UART_RX_PROBE
#undef  ESC_UART_SOFT_TEST
#define ESC_UART_BRINGUP      0
#define ESC_UART_BRINGUP_P1   0
#define ESC_UART_RAW_RX_ACK   0
#define ESC_UART_RX_PROBE     0
#define ESC_UART_SOFT_TEST    0
#endif

/* ------------------------------------------------------------------ *
 * 5. 结构性不变量
 *
 * 这些不是「建议」，是编译期就会停下来的硬约束。
 * ------------------------------------------------------------------ */

/* 5.1 没有任何 profile 允许上电自动使能功率级。
 *     功率级的每一次使能必须来自运行期的显式调用。 */
#if ESC_POWER_STAGE_ENABLE
#error "ESC_POWER_STAGE_ENABLE 在任何 profile 下都必须为 0：上电自动使能功率级会让未上桨的电调直接转起来。台架用 test run（bench）或 escSetPowerStageEnable()"
#endif

/* 5.2 UART1 归位到 P3.0/P3.1 的那档（P3 引脚）与控制台互斥。
 *     这条与 targets.h 里原有的 #error 是**同一条**，只是搬到这里，
 *     因为引脚组的选择权现在在 profile 头。注意它**只**约束
 *     ESC_UART_BRINGUP 且 !ESC_UART_BRINGUP_P1：
 *       - P1 引脚那两档 UART1 仍在 P1.6/P1.7，不构成引脚冲突；
 *       - softtest 档历史上就允许带控制台（见 5.2b），因为
 *         softUartTestRun() 用 uart_bringup.c 的全轮询收发，
 *         从不调 debug_uartPoll()/debugUartWrite*()。
 *     放宽这里的判据会让 P3 档把 UART1 驱动在两个引脚组上。 */
#if ESC_UART_BRINGUP && !ESC_UART_BRINGUP_P1 && (ESC_DEBUG_UART_ENABLE || ESC_BRINGUP_LED)
#error "P3 引脚的 UART bring-up 档独占 UART1：控制台与阶段信标都必须关"
#endif

/* 5.2b softtest 档不许同时开阶段信标或 bring-up（信标要 P3.0/P3.1，
 *      而这两档的 UART1 正占着这两个脚）。与 targets.h 原有的 #error 同义。 */
#if ESC_UART_SOFT_TEST && (ESC_BRINGUP_LED || ESC_UART_BRINGUP)
#error "ESC_UART_SOFT_TEST 独占 UART1：阶段信标与 bring-up 档都必须关"
#endif

/* 5.3 隔离串口档绝不许带电机测试：测试路径会调 escSetPowerStageEnable(1)
 *     去使能功率级，而隔离档根本没有初始化电机外设，那会让 ENABLE 引脚
 *     在一个「不该驱动」的状态下被拉起来。 */
#if ESC_IMAGE_ISOLATED_UART_LOOP && ESC_MOTOR_TEST_ENABLE
#error "隔离串口 profile 不许同时打开 ESC_MOTOR_TEST_ENABLE"
#endif

#if ESC_IMAGE_ISOLATED_UART_LOOP && !ESC_UART_BRINGUP && !ESC_UART_SOFT_TEST
#error "ESC_IMAGE_ISOLATED_UART_LOOP=1 时必须有 ESC_UART_BRINGUP 或 ESC_UART_SOFT_TEST"
#endif

#if !ESC_IMAGE_ISOLATED_UART_LOOP && (ESC_UART_BRINGUP || ESC_UART_SOFT_TEST)
#error "ESC_UART_BRINGUP / ESC_UART_SOFT_TEST 只能在隔离串口 profile 里打开"
#endif

/* 5.4 RX 探针要 P3.1 空闲，所以只允许出现在 P1 引脚的 bring-up 档。 */
#if ESC_UART_RX_PROBE && (!ESC_UART_BRINGUP_P1 || !ESC_BRINGUP_LED)
#error "ESC_UART_RX_PROBE 需要 P1 引脚的 UART bring-up 档且 ESC_BRINGUP_LED=1"
#endif

/* 5.5 控制台依赖运行期配置吗？不依赖 —— @1 ping / @1 status 在
 *     ESC_RUNTIME_CONFIG_ENABLE=0 时照样工作，runtimeConfigNodeAddress()
 *     退化成编译期节点号（见 app/Src/runtime_config.c 的禁用分支）。
 *     所以这里不设约束，只记录这个事实。 */

/* 5.6 ESC_BOOT_TRACE 与 ESC_DEBUG_UART_ENABLE 的耦合是 targets.h 里
 *     ESC_BOOT_STEP 的既有写法：两者都为 1 才记 RAM，否则走关闭分支。
 *     production 两者都是 0。
 *
 *     ⚠ 关闭分支现在是 `do { } while (0)`，**不是** `((void)(ch))`。
 *       原来的 `((void)(ch))` 会让 production 产生 9 条 main.c 的 C138
 *       （7 条来自 ESC_BOOT_STEP，2 条来自 main.c 的 escResetDiagDump，
 *       因为 production 同时关掉了复位诊断），项目自己的「编译期零告警」
 *       基线因此不成立。两条替代写法都试过且都不行：`((void)0)` 照样报
 *       C138（编译器不特判 void 转换字面量），`((void)(x), (void)0)` 报
 *       error C85（逗号运算符两侧不能都是 void）。空语句块是唯一干净的。
 *
 *     ⚠ 代价（实际的当前行为，不是「可能」）：关闭分支**不求值、不做类型
 *       检查**宏参数。现有 9 个调用点传的都是字符或字符串字面量，没有
 *       副作用会丢，但若将来传入变量或有副作用的表达式，它会被静默接受。
 *       详细推导见 targets.h 的 ESC_BOOT_STEP 与 main.c 的
 *       escResetDiagDump 注释（两处都记录了同一件事）。 */

#endif /* INC_ESC_IMAGE_PROFILE_H_ */
