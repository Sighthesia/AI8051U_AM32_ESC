#ifndef BOOT_LED_H
#define BOOT_LED_H

#include "mcu.h"

/* P4.1 阶段 LED。默认关 —— 它会忙等阻塞主循环，且抢走示波器上的换相
   观察点。bring-up 定位「app 死在哪一步」时才在 Define 里置 1。 */
#ifndef ESC_BOOT_LED
#define ESC_BOOT_LED      0
#endif

void boot_led_init(void);
void boot_led_flash(uint8_t count);
void boot_led_heartbeat(void);

/* 活性探针：把 P3.0 / P3.1 当普通 IO 推挽输出，反相慢速方波，永不返回。
   只用 P3.0 —— 它是唯一被证明接好的引脚（STC-ISP 烧录全程靠它握手）。
   万用表在 P3.0 对 GND 上看到 0V/5V 摆动 = 固件在跑；恒定 = 没跑起来。 */
/* 二分档：工程不变、main() 换成厂商例程那份最小实现。默认关。 */
#ifndef ESC_VENDORMAIN
#define ESC_VENDORMAIN    0
#endif

#ifndef ESC_LIVENESS
#define ESC_LIVENESS     0
#endif
void liveness_probe(void);

#endif
