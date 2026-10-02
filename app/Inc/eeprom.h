/*
 * eeprom.h —— 参数结构 EEprom_t（出厂值见 app/Mcu/8051u/Src/eeprom.c）
 *
 * 上游蓝本：docs/ref/AM32/Inc/eeprom.h（2.21）
 * 参考实现：docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18/Mcu/8051u/Inc/eeprom.h
 * 归属：代理 B（AM32 源移植层）。
 *
 * ==================================================================== *
 * ⚠⚠ 本文件**遮蔽**了 app/Mcu/8051u/Inc/eeprom.h，不是重复定义
 * ==================================================================== *
 *
 * uvproj 的 IncludePath 是 `.\Inc;.\Mcu\8051u\Inc;...`，**`.\Inc` 在前**，
 * 所以任何 `#include "eeprom.h"`（包括 app/Mcu/8051u/Src/eeprom.c 里的那一行）
 * 拿到的都是本文件。因此本文件必须是硬件层那份 eeprom.h 的**超集**：
 * 除了 EEprom_t，还必须提供它用到的 EEPROM_DEFAULT_SETTINGS_LEN
 * 和两个 flash 访问函数的声明（签名与硬件层 eeprom.c 的定义一致）。
 * 改这个文件之前先读 app/Mcu/8051u/Inc/eeprom.h。
 *
 * ==================================================================== *
 * 为什么内层 struct 叫 eeppack
 * ==================================================================== *
 *
 * C251 V5.60 **不支持匿名 struct 成员**（union / struct 里都不行）。
 * 实测：写 `struct { uint8_t a; };` 编译器不报错结构体本身，但
 *   1) 紧跟其后的成员声明报 C25 syntax error；
 *   2) 对匿名成员取字段报 C70 undefined member。
 * 参考实现 Icey7122 的做法是把内层 struct 命名成 eeppack
 * （同上 Inc/eeprom.h:78 `} eeppack;`），本工程沿用这个名字，
 * 于是 main.c 里所有 `eepromBuffer.X` 都写成 `eepromBuffer.eeppack.X`。
 * **这只是语法适配，字段偏移与上游 2.21 逐字节一致**，
 * app/Mcu/8051u/Src/eeprom.c 的 default_settings 注释里的偏移号可以对照。
 */
#ifndef INC_EEPROM_H_
#define INC_EEPROM_H_

#include "main.h"
#include "targets.h"

/* 上游 2.21 的参数布局。字段偏移见每行的注释，
 * 与 app/Mcu/8051u/Src/eeprom.c 的 default_settings 一一对应。 */
typedef union EEprom_u {
    struct {
        uint8_t reserved_0;         /* 0 */
        uint8_t eeprom_version;     /* 1 */
        uint8_t reserved_1;         /* 2 */
        struct {
            uint8_t major;          /* 3 */
            uint8_t minor;          /* 4 */
        } version;
        uint8_t max_ramp;           /* 5  0.1%/ms ~ 25%/ms */
        uint8_t minimum_duty_cycle; /* 6  0.2% ~ 51% */
        uint8_t disable_stick_calibration; /* 7 */
        uint8_t absolute_voltage_cutoff;  /* 8  1~100，每级 0.5V */
        uint8_t current_P;          /* 9  0-255 */
        uint8_t current_I;          /* 10 0-255 */
        uint8_t current_D;          /* 11 0-255 */
        uint8_t active_brake_power; /* 12 1-5% 占空比 */
        uint8_t brake_on_zero_throttle; /* 13 */
        char reserved_eeprom_3[3];  /* 14-16（2.21 遗留，原为 CRSF） */
        uint8_t dir_reversed;       /* 17 */
        uint8_t bi_direction;       /* 18 */
        uint8_t use_sine_start;     /* 19 */
        uint8_t comp_pwm;           /* 20 */
        uint8_t variable_pwm;       /* 21 */
        uint8_t stuck_rotor_protection; /* 22 */
        uint8_t advance_level;      /* 23 */
        uint8_t pwm_frequency;      /* 24 */
        uint8_t startup_power;      /* 25 */
        uint8_t motor_kv;           /* 26 */
        uint8_t motor_poles;        /* 27 */
        uint8_t brake_on_stop;      /* 28 */
        uint8_t stall_protection;   /* 29 */
        uint8_t beep_volume;        /* 30 */
        uint8_t telemetry_on_interval; /* 31 */
        struct {
            uint8_t low_threshold;  /* 32 0..255，见 loadEEpromSettings 换算 */
            uint8_t high_threshold; /* 33 */
            uint8_t neutral;        /* 34 */
            uint8_t dead_band;      /* 35 */
        } servo;
        uint8_t low_voltage_cut_off; /* 36 */
        uint8_t low_cell_volt_cutoff; /* 37 */
        uint8_t rc_car_reverse;     /* 38 */
        uint8_t use_hall_sensors;   /* 39 */
        uint8_t sine_mode_changeover_thottle_level; /* 40 */
        uint8_t drag_brake_strength; /* 41 */
        uint8_t driving_brake_strength; /* 42 */
        struct {
            uint8_t temperature;    /* 43 */
            uint8_t current;        /* 44 */
        } limits;
        uint8_t sine_mode_power;    /* 45 */
        uint8_t input_type;         /* 46 */
        uint8_t auto_advance;       /* 47 */
        uint8_t tune[128];          /* 48-175 */
        struct {
            uint8_t can_node;       /* 176 */
            uint8_t esc_index;      /* 177 */
            uint8_t require_arming; /* 178 */
            uint8_t telem_rate;     /* 179 */
            uint8_t require_zero_throttle; /* 180 */
            uint8_t filter_hz;      /* 181 */
            uint8_t debug_rate;     /* 182 */
            uint8_t term_enable;    /* 183 */
            uint8_t reserved[8];    /* 184-191 */
        } can;
    } eeppack;
    uint8_t buffer[192];
} EEprom_t;

/* ⚠ xdata 存储类必须与 app/Src/main.c 的定义、以及 common.h 的 extern
 *   **三者一致**，否则报 C53 redefinition: different memory spaces。 */
extern EEprom_t xdata eepromBuffer;

/* AM32 电机参数是编译期常量（契约 C-02）：读 = 从 default_settings 拷贝，
 * 写 = 空函数。独立 runtime_config 模块负责节点运行配置。声明与
 * app/Mcu/8051u/Src/eeprom.c 的定义逐字一致。
 * ⚠ 形参名从上游的 `data` 改成 `buf`：`data` 是 C251 的存储类关键字
 *   （near data），写成 `uint8_t *data` 会被解析成「指针 + 存储类」，
 *   紧跟的逗号就报 C25。调用方只看类型，不受影响。 */
extern void read_flash_bin(uint8_t *buf, uint32_t add, int out_buff_len);
extern void save_flash_nolib(uint8_t *buf, int length, uint32_t add);

/* app/Mcu/8051u/Src/eeprom.c 会用到（原本定义在 app/Mcu/8051u/Inc/eeprom.h，
 * 而那个头被本文件遮蔽了，所以在这里补一份，见文件头的说明）。 */
#define EEPROM_DEFAULT_SETTINGS_LEN   192

#endif /* INC_EEPROM_H_ */
