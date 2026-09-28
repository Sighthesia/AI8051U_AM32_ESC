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

#endif
