/*
 * function.c
 *
 *  Created on: 2024年12月1日
 *      Author: 17263
 */
#include "functions.h"


int32_t map(int32_t x, int32_t in_min, int32_t in_max, int32_t out_min, int32_t out_max)
{
    if (x < in_min) {
        x = in_min;
    }
    if (x > in_max) {
        x = in_max;
    }
    return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}

/* doPidCalculations() —— 2.21 起由 main.c 定义 */

uint32_t getAbsDif(int16_t number1, int16_t number2){
	int16_t result = number1 - number2;
    if (result < 0) {
        result = -result;
    }
    return (uint32_t)result;
}

/*
  delay by microseconds, max 65535
  AI8051U 上用 T3 单次计数实现，不占用主循环定时器
 */
/*
  ⚠⚠ 这个 while 循环**曾经被编译器整个优化掉**，delayMicros 变成空操作。

  厂商头文件里 T3IF 是 `sbit T3IF = AUXINTIF^1;`（stc8051u_32bit.h:441），
  **没有 volatile**。C 标准允许编译器假定非 volatile 对象在循环体内不变，
  于是 `while (!T3IF);` 被折叠成一次测试，函数体只剩 17 字节、读完就 RET。

  后果是全部微秒级延时同时失效：ADC_Init 的 5ms 上电等待、debug_uart 的
  104µs 位延时、boot_led 的闪灯、esc_control 的帧节拍，全都变成空转。
  连带一个很迷惑的现象：阶段 LED 本该是 1Hz 慢闪，因为延时没了反而会变成
  高速方波，示波器上一目了然 —— 这也是「固件确实没执行」的一个反证。

  修法：经一个 volatile 中转变量读，这样每次迭代都强制重新读 T3IF。
  不能直接给 sbit 加 volatile（头文件是厂商的，改了会被升级冲掉）。
*/
static volatile uint8_t delay_micros_flag;

void delayMicros(uint32_t micros) {
	T3R = 0;
	TMR3_RELOAD(micros);
	T3IF = 0;
	T3R = 1;
	while (1) {
		delay_micros_flag = T3IF;
		if (delay_micros_flag) break;
	}
}

/*
  delay in millis, convenience wrapper around delayMicros
 */
void delayMillis(uint32_t millis) {
    while (millis-- > 0) {
        delayMicros(1000UL);
    }
}

uint8_t update_crc8(uint8_t crc, uint8_t crc_seed)
{
    uint8_t crc_u, i;
    crc_u = crc;
    crc_u ^= crc_seed;
    for (i = 0; i < 8; i++) {
        crc_u = (crc_u & 0x80) ? 0x7 ^ (crc_u << 1) : (crc_u << 1);
    }
    return (crc_u);
}

uint8_t get_crc8(uint8_t* Buf, uint8_t BufLen)
{
    uint8_t crc = 0, i;
    for (i = 0; i < BufLen; i++) {
        crc = update_crc8(Buf[i], crc);
    }
    return (crc);
}

#ifdef MCU_AT421
void gpio_mode_QUICK(gpio_type* gpio_periph, uint32_t mode,
    uint32_t pull_up_down, uint32_t pin)
{
    gpio_periph->cfgr = (((((gpio_periph->cfgr))) & (~(((pin * pin) * (0x3UL << (0U)))))) | (((pin * pin) * mode)));
}
void gpio_mode_set(gpio_type* gpio_periph, uint32_t mode, uint32_t pull_up_down,
    uint32_t pin)
{
    gpio_periph->cfgr = (((((gpio_periph->cfgr))) & (~(((pin * pin) * (0x3UL << (0U)))))) | (((pin * pin) * mode)));
    gpio_periph->pull = ((((((gpio_periph->pull))) & (~(((pin * pin) * (0x3UL << (0U)))))) | (((pin * pin) * pull_up_down))));
}
#endif

#ifdef MCU_AT415
void gpio_mode_QUICK(gpio_type* gpio_periph, uint32_t mode,
    uint32_t pull_up_down, uint32_t pin)
{
    __disable_irq();
    gpio_init_type gpio_init_struct;
    gpio_default_para_init(&gpio_init_struct);

    if (GPIO_MODE_MUX) {
    }

    gpio_init_struct.gpio_mode = mode;
    gpio_init_struct.gpio_pins = pin;
    gpio_init_struct.gpio_pull = pull_up_down;

    gpio_init(gpio_periph, &gpio_init_struct);

    __enable_irq();
}
#endif
