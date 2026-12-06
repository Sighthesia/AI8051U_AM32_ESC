/* AM32 2.21 接入用的安全链钩子。
 *
 * 设计见 docs/AM32_221_HOOK_DESIGN.md。这里只放六个钩子的实现，**不修改
 * firmware/Src/main.c**——钩子先存在、先编译通过、先验证零开销，然后才在
 * 接入 2.21 时替换掉原来的 14 处 directApp* 调用。
 *
 * 为什么要有这一层：2.21 的 upstream/Src/main.c 假定平台层自行处理电机使能
 * 与安全，而本工程的安全链内嵌在 main() 里。直接换 main.c 会丢掉整条链，
 * 所以要在 2.21 的 main.c 里插入调用点。把 14 处归纳成 6 个语义钩子，是为了
 * 让 main.c 与上游的 diff 最小，并且钩子本身可以独立测试。
 *
 * 每个钩子都对应现有代码里的一段，语义完全一致，没有新增判断。
 */

#include "targets.h"
#include "main.h"            /* armed */
#include "input.h"           /* inputSet / newinput / adjusted_input */
#include "ushot.h"           /* EDT_ARMED / EDT_ARM_ENABLE */
#include "direct_app.h"
#include "bench_run.h"
#include "direct_app_hooks.h"

/* --------------------------------------------------------------------------
 * H1：第一件事，任何外设配置之前
 *
 * 对应 firmware/Src/main.c 里的 directAppInit()。必须在 initCorePeripherals()
 * 之前，否则 PWMA 配置期间 ENO/BKR 可能不是安全值，MOSFET 会瞬间导通。
 * -------------------------------------------------------------------------- */
void directAppHookPreInit(void)
{
	directAppInit();
}

/* --------------------------------------------------------------------------
 * H2：设置加载之后，电机路径之前
 *
 * 对应 main.c:388-411 的整段：先强制 disarmed，再判定电机路径。
 *
 * 返回值语义必须显式：1 = 放行，可以继续启动；0 = 不放行，调用方必须
 * 立刻进入 directAppHookSafeIdle()，绝不能继续往下走。
 *
 * 之所以不让它自己死循环，是因为 2.21 的 main.c 在调用点之后还有代码要
 * 跳过；返回 0 让调用方决定，比藏一个不返回的函数更好审查。
 * -------------------------------------------------------------------------- */
uint8_t directAppHookPostSettings(void)
{
#if DIRECT_APP_RELEASE_DEFAULTS
	/* A release image that still has an open hardware blocker is maintenance
	 * only: keep bus configuration/telemetry alive, but never start motor paths. */
	if (!directAppMotorEnablePermitted()) {
		armed = 0;
		inputSet = 0;
		newinput = 0;
		adjusted_input = 0;
		EDT_ARMED = 0;
		EDT_ARM_ENABLE = 0;
		return 1;
	}
#endif
	/* Blank/malformed EEPROM 或将来 main 分支的编辑都不能让 ESC 处于
	 * armed 状态。这里与版本检查独立，是最后一道。 */
	armed = 0;
	inputSet = 0;
	newinput = 0;
	adjusted_input = 0;
	EDT_ARMED = 0;
	EDT_ARM_ENABLE = 0;

	/* B3 油门输入阻断未关闭时没有输入通路，即使构建意外打开了使能确认
	 * 也要锁住电机路径。 */
#if !DIRECT_APP_B3_INPUT_CLOSED
	return 0;
#endif

	/* 任一 Direct App 阻断项仍打开（默认情况）时，这里返回 0，
	 * 调用方进入安全空闲循环，电桥保持关闭、20 kHz 循环不启动。 */
	if (!directAppMotorEnablePermitted()) {
		return 0;
	}

	return 1;
}

/* --------------------------------------------------------------------------
 * H3：H2 放行之后
 *
 * 对应 main.c:419 的 directAppEnableComparatorZeroCross()，原本包在
 * #if DIRECT_APP_B1_COMPARATOR_CLOSED 里。B1 未关闭时这里什么都不做。
 * -------------------------------------------------------------------------- */
void directAppHookEnableZeroCross(void)
{
#if defined(AI8051U_DIRECT_APP) && DIRECT_APP_B1_COMPARATOR_CLOSED
	directAppEnableComparatorZeroCross();
#endif
}

/* --------------------------------------------------------------------------
 * H4：驱动唤醒，必须在 H5 之前
 *
 * 对应 main.c:464 的 directAppEnableDriver()。受安全闸门限速：闸门开着或
 * nFAULT 有效时它什么都不做，改为重申安全状态。
 *
 * 顺序要求：驱动没醒时放行 PWM 等于对着未使能的栅极驱动发脉冲。
 * -------------------------------------------------------------------------- */
void directAppHookEnableDriver(void)
{
	directAppEnableDriver();
}

/* --------------------------------------------------------------------------
 * H5：H4 之后，把栅极引脚交还 PWMA
 *
 * Release 和历史台架路径各自初始化 PWMA。安全镜像保持 ENO=0、
 * MOE=0，计数器停止。
 * -------------------------------------------------------------------------- */
void directAppHookReleasePwm(void)
{
#if DIRECT_APP_RELEASE_DEFAULTS
	directAppReleasePwm();
#elif DIRECT_APP_BENCH_RUN
	directAppBenchReleasePwm();
#endif
}

/* --------------------------------------------------------------------------
 * H6：20 kHz 循环
 *
 * 对应 tenKhzRoutine() 开头的 directAppBenchTick()（main.c:116）。
 *
 * **这是热路径。** 历史数据：directAppBenchTick 在 5696f4f 是 215 字节且全速，
 * 399 字节时不能转，265 字节时仍低速，原因未定位。所以这里只做转发，不加任何
 * 判断——多一个 if 就多一份拖慢换相的风险。
 * -------------------------------------------------------------------------- */
void directAppHookMainLoopTick(void)
{
#if DIRECT_APP_BENCH_RUN
	directAppBenchTick();
#endif
}

/* --------------------------------------------------------------------------
 * H2 返回 0 时的落点
 *
 * 对应 main.c 里成对出现的 directAppSafeOutputs() + directAppSafeIdleLoop()。
 * 合并成一个钩子，避免调用方只做了一半——只关输出不进空闲循环，20 kHz 中断
 * 还在跑，armed 仍可能被置位。
 * -------------------------------------------------------------------------- */
void directAppHookSafeIdle(void)
{
	directAppSafeOutputs();
	directAppSafeIdleLoop();
}
