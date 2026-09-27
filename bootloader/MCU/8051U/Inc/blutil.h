/*
  MCU specific utility functions for the bootloader

  移植蓝本：docs/ref/Icey7122_AM32_AI8051U/AM32_Bootloader_AI8051U/MCU/8051U/Inc/blutil.h
  改动：
   - 微秒计时器改用 T3（1T 模式），按 40MHz MCLK 重新核算预分频
   - 时钟配置与 app/Mcu/8051u/Src/peripherals.c 的 configSystemClock() 保持一致
   - 新增 bl_board_init()：刷写期间强制栅极驱动关断
 */
#ifndef __BLUTIL_H
#define __BLUTIL_H

/*
  目标 AI8051U-34K64：64KB flash / 34KB RAM
  flash 尺寸用 BOARD_FLASH_SIZE 表达（决定 EEPROM 偏移与 deviceInfo 里的
  flash size code）；RAM 只在跳转校验里用得到，本移植不校验 RAM 范围，
  所以不定义 RAM_BASE / RAM_SIZE。
 */
#define BOARD_FLASH_SIZE 64

/* MCLK 频率（MHz），与固件 targets.h 的 CPU_FREQUENCY_MHZ 一致 */
#ifndef CPU_FREQUENCY_MHZ
#define CPU_FREQUENCY_MHZ 40
#endif

/*
  1T 模式下 1 计 = 1 / CPU_FREQUENCY_MHZ us，
  取预分频 CPU_FREQUENCY_MHZ-1 则 1 计 = 1us
 */
#define BL_TIMER_PRESCALER   (CPU_FREQUENCY_MHZ - 1)

/*
  initialise timer for 1us per tick  (Timer3, 1T mode, auto reload)
 */
#define bl_timer_init()              \
{                                   \
    TM3PS = BL_TIMER_PRESCALER;     \
    T4T3M &= 0xf9;                  /* clear T3R, T3x12 */ \
    T4T3M |= 0x02;                  /* T3 1T mode */       \
    T3H = 0x00;                     \
    T3L = 0x00;                     \
    T4T3M |= 0x08;                  /* T3R = 1, start */    \
}

/*
  disable timer, ready for app start
  固件的 tenKhzRoutine / 调试台都重新配置 T3，这里先停掉
 */
#define bl_timer_disable()   (T4T3M &= 0xf7)

/*
  1us tick counter
  T3H/T3L 非原子读：先读高字节再读低字节，若高字节在读低位期间变化则重读。
  位同步 19200 波特只需 ±5% 精度，这里做稳定读已经远超需求。
 */
static uint16_t bl_timer_us(void)
{
    uint8_t h, l, h2;
    do {
        h = T3H;
        l = T3L;
        h2 = T3H;
    } while (h != h2);
    return (uint16_t)(((uint16_t)h << 8) | l);
}

/* bl_timer_reset() / bl_timer_elapsed() 在 main.c 里以函数实现，
   这里不提供宏，避免与函数定义冲突 */

/*
  初始化时钟：MCLK = 40MHz

  与 app/Mcu/8051u/Src/peripherals.c 的 configSystemClock() 完全一致：
  使用 STC 内部 48MHz IRC（IRC48MCR）经 MCLKOCR 分频得到 40MHz MCLK。

  板上有 40MHz 外部晶振（网表 X1，OSC_IN=P5.7 / OSC_OUT=P5.6），但固件与
  参考移植（Icey7122）都走内部 IRC。Bootloader 沿用同一配置，好处是：
   - 位同步时基与固件完全一致，不受 ISP 烧录时时钟源设置影响
   - 已在同一块硬件上验证过（固件 + 参考 bootloader）
 */
#define bl_clock_config()     \
{                             \
    EA = 0;                    \
    CKCON = 0x00;              \
    WTST = 0;                  \
    P_SW2 = 0x80;              \
    USBCLK &= ~(3 << 5);       \
    USBCLK |= (2 << 5);        \
    USBCLK |= (1 << 7);        \
    NOP5();                    \
    CLKSEL |= (1 << 7);        \
    CLKSEL |= (1 << 6);        \
    MCLKOCR = 0x01;            \
    IRC48MCR = 0x80;           \
    while (!(IRC48MCR & 1))    \
        ;                      \
    IRCBAND &= ~(3 << 6);      \
    IRCBAND |= (2 << 6);       \
    DMAIR = 0x3F;              \
    HSCLKDIV = 0x00;           \
    EA = 1;                    \
}

#define bl_gpio_init()  gpio_mode_set(input_port, mode_set_pin, GPIO_Mode_IPU)

/*
  板级安全初始化（网表 docs/Netlist_五寸六旋翼_双路BLDC电调_2026-09-14.tel）：
   - P3.5 = DRV8320 EN   → 拉低，栅极驱动保持关断
   - P3.3 = DRV8320 nFAULT → 输入上拉（开漏）
   - P0.0-P0.5 = 三相 PWM → 高阻输入，绝不驱动
  Bootloader 阶段还没跳转应用，必须自己保证功率级不被误触发。
 */
/* 写成函数而不是「块宏 + 结尾分号」：C251 不接受后者 */
static void bl_board_init(void)
{
    /* gpio_clear(port,pin) 取的是 sbit 名，不是掩码 */
    gpio_clear(P3, P35);
    gpio_mode_set(P3, GPIO_ModePin_5, GPIO_Mode_Out_PP);
    gpio_mode_set(P3, GPIO_ModePin_3, GPIO_Mode_IPU);
    /* P0.0-P0.5 是三相 PWM 六路，必须全高阻（0x3F，不是 GPIO_ModePin_LOW 的 0x0F） */
    gpio_mode_set(P0, 0x3F, GPIO_Mode_IN_FLOATING);
}

/*
  return true if the MCU booted under a software reset
 */
#define bl_was_software_reset() (RSTFLAG & 0x04)

/*
  跳转前收尾：关中断 + 停微秒计时器。
  上游 Mcu/f421/Inc/blutil.h:137-152 的 jump_to_application() 就是这么做的；
  固件的 TMR3_Init() 会重新配置 T3，但先把状态交干净。
 */
static void bl_prepare_for_jump(void)
{
    __disable_irq();
    bl_timer_disable();
}

/*
  jump from the bootloader to the application code
  C251 是绝对寻址，直接 cast 成函数指针调用即可（参考移植的做法）
 */
#define jump_to_application() ((void (far *)())(MCU_FLASH_START + FIRMWARE_RELATIVE_START))();

/* 无 RGB LED 指示（netlist 的 P4.1 是比较器输出，不是 LED 状态口） */
#define bl_led_init()      do { } while (0)
#define bl_led_on()        do { } while (0)
#define bl_led_off()       do { } while (0)
#define bl_led_red_on()    do { } while (0)
#define bl_led_set_error(e) do { (void)(e); } while (0)
#define bl_led_update()    do { } while (0)

#endif /* __BLUTIL_H */
