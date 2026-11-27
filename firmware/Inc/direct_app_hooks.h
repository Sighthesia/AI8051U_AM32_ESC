/* AM32 2.21 接入用的安全链钩子，声明。
 *
 * 设计见 docs/AM32_221_HOOK_DESIGN.md，实现在 firmware/Src/direct_app_hooks.c。
 *
 * 这些钩子存在的唯一目的是让 AM32 2.21 的 upstream/Src/main.c 能调用本工程的
 * 安全链，而不必把 14 处 directApp* 调用直接撒进上游代码。接入时 main.c 只调
 * 这七个符号。
 *
 * 现在**没有任何调用者**：firmware/Src/main.c 仍然直接调 directApp*。这一步
 * 只保证钩子能编译、且不改变现有行为。
 */

#ifndef DIRECT_APP_HOOKS_H
#define DIRECT_APP_HOOKS_H

/* C251 没有 <stdint.h>；uint8_t 由 mcu.h 提供，与 direct_app.h 的做法一致。 */
#include "mcu.h"

/* H1：main() 第一件事，任何外设配置之前。 */
void directAppHookPreInit(void);

/* H2：设置加载之后、电机路径之前。
 * 返回 1 = 放行；返回 0 = 调用方必须立刻调 directAppHookSafeIdle()，
 * 不得继续启动流程。 */
uint8_t directAppHookPostSettings(void);

/* H3：H2 返回 1 之后，使能过零比较器（B1 关闭时无操作）。 */
void directAppHookEnableZeroCross(void);

/* H4：唤醒 DRV8320H。必须在 H5 之前。 */
void directAppHookEnableDriver(void);

/* H5：把栅极引脚交还 PWMA。必须在 H4 之后。 */
void directAppHookReleasePwm(void);

/* H6：20 kHz 循环，热路径，只做转发。 */
void directAppHookMainLoopTick(void);

/* H2 返回 0 时的落点：关输出 + 进入安全空闲循环（不返回）。 */
void directAppHookSafeIdle(void);

#endif /* DIRECT_APP_HOOKS_H */
