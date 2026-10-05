/*
 * runtime_config.c - persistent node address in the last 512-byte IAP page
 *
 * The record is intentionally independent from EEprom_t. Motor parameters
 * still come from the compile-time default_settings[192] image.
 *
 * ------------------------------------------------------------------ *
 * ESC_RUNTIME_CONFIG_ENABLE 门控（profile，见 app/Inc/esc_image_profile.h）
 *
 *   1 = 完整实现：读/校验最后一页 Flash，`set node` 能写进去。
 *   0 = **编译期桩**：同样的公开函数、同样的签名，但
 *       runtimeConfigNodeAddress() 恒返回编译期 ESC_NODE_ADDRESS，
 *       runtimeConfigSave() 恒返回 0 且**一个 IAP 寄存器都不碰**。
 *
 * 为什么 production 要编译掉这条路径（而不是留着只是不用）：
 *   1. 它是全工程**唯一**会在运行期擦写 Flash 的代码。装机固件带着一条
 *      「按命令擦掉最后一页」的路径，而那条命令来自与飞控同线的控制总线。
 *      把「唯一的写路径」从装机镜像里拿掉，比在文档里写「别用它」可靠。
 *   2. 节点地址本来就由编译期决定（app/target/{A,B}/esc_node.h + 各 target
 *      的 IncludePath 首项）。运行期改它只会让「这颗片是几号电机」这件事
 *      取决于一片可以被擦掉的 Flash —— 烧错片子时症状是两台电机抢一个油门，
 *      那种故障从 Flash 里查不出来。
 *
 * ⚠ 桩实现里 runtimeConfigConsoleNode() 恒返回「广播」。这不是随便选的：
 *   main.c 的遥测/ESC_INFO 发送闸门判的就是它，而出厂
 *   telemetry_on_interval = 0、send_esc_info_flag 全工程无人置 1，所以
 *   两条路都走不到。返回广播 = 与「Flash 里没有有效记录」时的返回值一致，
 *   因此**生产镜像的发送行为与本门控之前逐位相同**。
 */
#include "runtime_config.h"
#include "main.h"
#include "targets.h"
#include "eeprom.h"
#include "peripherals.h"
#include "string.h"

#if ESC_RUNTIME_CONFIG_ENABLE

/* app/Inc/eeprom.h intentionally shadows the hardware eeprom header. Keep
 * these IAP commands local so the AM32 compatibility header stays unchanged. */
#define RUNTIME_IAP_STANDBY()  (IAP_CMD = 0)
#define RUNTIME_IAP_READ()     (IAP_CMD = 1)
#define RUNTIME_IAP_WRITE()    (IAP_CMD = 2)
#define RUNTIME_IAP_ERASE()    (IAP_CMD = 3)
#define RUNTIME_IAP_ENABLE()   (IAPEN = 1)
#define RUNTIME_IAP_DISABLE()  (IAP_CONTR = 0, IAP_CMD = 0, IAP_TRIG = 0, IAP_ADDRH = 0xFF, IAP_ADDRL = 0xFF)

uint8_t runtime_config_node = ESC_NODE_ADDRESS;
uint8_t runtime_config_valid = 0;
static uint8_t runtime_config_console = RUNTIME_CONFIG_CONSOLE_BROADCAST;

/* 把 Flash 里读出来的 console 字节夹到合法域。
 * 旧记录是 0xFF（「未设置」）→ 归一化成 0（广播）；被写坏的值也归一化成 0，
 * 宁可两片都说话（线上一片乱码、但另一片还能读），也不要两片都不说话。 */
static uint8_t runtimeConfigNormalizeConsole(uint8_t raw)
{
    if (raw > RUNTIME_CONFIG_NODE_MAX) {
        return RUNTIME_CONFIG_CONSOLE_BROADCAST;
    }
    return raw;
}

static uint16_t runtimeConfigCrc16(const uint8_t *buf, uint8_t length)
{
    uint16_t crc = 0;
    uint8_t i;
    uint8_t bit_index;

    for (i = 0; i < length; i++) {
        crc ^= buf[i];
        for (bit_index = 0; bit_index < 8U; bit_index++) {
            if (crc & 1U) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001U);
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

static void runtimeConfigReadRecord(runtime_config_record_t *record)
{
    memcpy(record, (uint8_t volatile far *)RUNTIME_CONFIG_FLASH_ADDRESS,
           RUNTIME_CONFIG_RECORD_LEN);
}

static uint8_t runtimeConfigRecordValid(const runtime_config_record_t *record)
{
    uint16_t crc;

    if (record->bytes[0] != RUNTIME_CONFIG_MAGIC0 ||
        record->bytes[1] != RUNTIME_CONFIG_MAGIC1 ||
        record->bytes[2] != RUNTIME_CONFIG_VERSION ||
        record->bytes[3] != RUNTIME_CONFIG_RECORD_LEN ||
        record->bytes[4] < RUNTIME_CONFIG_NODE_MIN ||
        record->bytes[4] > RUNTIME_CONFIG_NODE_MAX) {
        return 0;
    }
    crc = runtimeConfigCrc16((const uint8_t *)record, 8U);
    return (uint8_t)(crc == (uint16_t)(record->bytes[8] |
                                       ((uint16_t)record->bytes[9] << 8)));
}

void runtimeConfigLoad(void)
{
    runtime_config_record_t record;

    runtimeConfigReadRecord(&record);
    if (runtimeConfigRecordValid(&record)) {
        runtime_config_node = record.bytes[4];
        /* 旧记录（2026-10-03 之前写的）byte 5 = 0xFF = 「未设置」。
         * 归一化成 0（广播），这样旧 Flash 内容直接就是可用的默认行为，
         * 不需要迁移、不需要擦写页面。 */
        runtime_config_console = runtimeConfigNormalizeConsole(record.bytes[5]);
        runtime_config_valid = 1;
    } else {
        runtime_config_node = ESC_NODE_ADDRESS;
        runtime_config_console = RUNTIME_CONFIG_CONSOLE_BROADCAST;
        runtime_config_valid = 0;
    }
}

void runtimeConfigRestoreDefaults(void)
{
    runtime_config_node = ESC_NODE_ADDRESS;
    runtime_config_console = RUNTIME_CONFIG_CONSOLE_BROADCAST;
    runtime_config_valid = 0;
}

uint8_t runtimeConfigIsValid(void)
{
    return runtime_config_valid;
}

uint8_t runtimeConfigNodeAddress(void)
{
    return runtime_config_node;
}

uint8_t runtimeConfigSetNodeAddress(uint8_t node)
{
    if (node < RUNTIME_CONFIG_NODE_MIN || node > RUNTIME_CONFIG_NODE_MAX) {
        return 0;
    }
    runtime_config_node = node;
    runtime_config_valid = 0;
    return 1;
}

uint8_t runtimeConfigConsoleNode(void)
{
    return runtime_config_console;
}

uint8_t runtimeConfigSetConsoleNode(uint8_t node)
{
    /* 0 = 广播（两颗都发言）；1..RUNTIME_CONFIG_NODE_MAX = 独占发言。
     * 其它值一律夹到合法域，避免一个坏字节就让两颗都闭嘴。 */
    if (node > RUNTIME_CONFIG_NODE_MAX) {
        node = RUNTIME_CONFIG_CONSOLE_BROADCAST;
    }
    runtime_config_console = node;
    return 1;
}

uint8_t runtimeConfigSave(void)
{
    uint8_t xdata page[RUNTIME_CONFIG_PAGE_SIZE];
    runtime_config_record_t record;
    uint32_t i;
    uint8_t previous_ea;

    if (runtime_config_node < RUNTIME_CONFIG_NODE_MIN ||
        runtime_config_node > RUNTIME_CONFIG_NODE_MAX) {
        return 0;
    }

    for (i = 0; i < RUNTIME_CONFIG_PAGE_SIZE; i++) {
        page[i] = 0xFFU;
    }

    record.bytes[0] = RUNTIME_CONFIG_MAGIC0;
    record.bytes[1] = RUNTIME_CONFIG_MAGIC1;
    record.bytes[2] = RUNTIME_CONFIG_VERSION;
    record.bytes[3] = RUNTIME_CONFIG_RECORD_LEN;
    record.bytes[4] = runtime_config_node;
    record.bytes[5] = runtime_config_console;   /* console 独占发言节点 */
    record.bytes[6] = 0xFFU;
    record.bytes[7] = 0xFFU;
    {
        uint16_t crc = runtimeConfigCrc16((const uint8_t *)&record, 8U);
        record.bytes[8] = (uint8_t)crc;
        record.bytes[9] = (uint8_t)(crc >> 8);
    }
    memcpy(page, &record, RUNTIME_CONFIG_RECORD_LEN);

    previous_ea = EA;
    EA = 0;
    RUNTIME_IAP_ENABLE();
    CMD_FAIL = 0;
    RUNTIME_IAP_ERASE();
    IAP_ADDRE = (uint8_t)(RUNTIME_CONFIG_FLASH_ADDRESS >> 16);
    IAP_ADDRH = (uint8_t)(RUNTIME_CONFIG_FLASH_ADDRESS >> 8);
    IAP_ADDRL = (uint8_t)RUNTIME_CONFIG_FLASH_ADDRESS;
    IAP_TRIG = 0x5A;
    IAP_TRIG = 0xA5;
    _nop_(); _nop_(); _nop_(); _nop_();
    if (CMD_FAIL) {
        RUNTIME_IAP_DISABLE();
        EA = previous_ea;
        return 0;
    }

    RUNTIME_IAP_WRITE();
    for (i = 0; i < RUNTIME_CONFIG_PAGE_SIZE; i++) {
        CMD_FAIL = 0;
        IAP_ADDRE = (uint8_t)((RUNTIME_CONFIG_FLASH_ADDRESS + i) >> 16);
        IAP_ADDRH = (uint8_t)((RUNTIME_CONFIG_FLASH_ADDRESS + i) >> 8);
        IAP_ADDRL = (uint8_t)(RUNTIME_CONFIG_FLASH_ADDRESS + i);
        IAP_DATA = page[i];
        IAP_TRIG = 0x5A;
        IAP_TRIG = 0xA5;
        _nop_(); _nop_(); _nop_(); _nop_();
        if (CMD_FAIL) {
            RUNTIME_IAP_DISABLE();
            EA = previous_ea;
            return 0;
        }
        if ((i & 0x0FU) == 0x0FU) {
            RELOAD_WATCHDOG_COUNTER();
        }
    }
    RUNTIME_IAP_DISABLE();
    EA = previous_ea;

    if (memcmp(page, (uint8_t volatile far *)RUNTIME_CONFIG_FLASH_ADDRESS,
               RUNTIME_CONFIG_PAGE_SIZE) != 0) {
        runtime_config_valid = 0;
        return 0;
    }

    runtimeConfigReadRecord(&record);
    if (!runtimeConfigRecordValid(&record)) {
        runtime_config_valid = 0;
        return 0;
    }
    runtime_config_node = record.bytes[4];
    runtime_config_console = runtimeConfigNormalizeConsole(record.bytes[5]);
    runtime_config_valid = 1;
    return 1;
}

#else /* !ESC_RUNTIME_CONFIG_ENABLE —— 编译期桩 */

/* ⚠ 下面三个符号**必须继续存在**：它们在 app/Inc/runtime_config.h 里是
 *   extern，被 esc_serial.c（节点号 / 自检报告）与 main.c（遥测发送闸门）
 *   引用，而那两个文件在 production 档里照常编译。把它们删掉会让
 *   production 链接失败，或者更糟 —— 让人「顺手加个 #if」把它们也关掉，
 *   于是节点号变成一个没人维护的魔数。 */

uint8_t runtime_config_node = ESC_NODE_ADDRESS;
uint8_t runtime_config_valid = 0;                    /* 恒为 0 = 「非来自 Flash」 */

/* C251 对「不引用的形参」报 warning C47，对 `(void)x` / `x = x` 报 C138。
 * 折中办法同 app/Mcu/8051u/Src/eeprom.c：把参数写进一个 volatile 变量 ——
 * 写 volatile 有真实副作用，优化器删不掉，于是既消除 C47 也不产生 C138。 */
static volatile uint8_t runtime_config_param_sink;

void runtimeConfigLoad(void)
{
    /* 桩：节点号恒为编译期值。不读 Flash，也就永远不会有「读到坏记录」。 */
}

void runtimeConfigRestoreDefaults(void)
{
    runtime_config_node = ESC_NODE_ADDRESS;
    runtime_config_valid = 0;
}

uint8_t runtimeConfigIsValid(void)
{
    return 0U;
}

uint8_t runtimeConfigNodeAddress(void)
{
    /* ⚠ 必须返回 ESC_NODE_ADDRESS，不能返回别的：escSerialOwnErpmByte()
     *   用它决定「本机取 KISS 帧里哪个 eRPM 字节」。返回错值 = 两片取同一个
     *   字节 = 两台电机跟同一个转速反馈闭环。这是节点寻址的全部意义所在。 */
    return ESC_NODE_ADDRESS;
}

uint8_t runtimeConfigSetNodeAddress(uint8_t node)
{
    /* 拒绝：编译期决定，不接受运行期改写。返回值 0 让调用方的
     * 「OK/ERR」应答诚实地报失败，而不是假装写成功了。 */
    runtime_config_param_sink = node;
    return 0U;
}

uint8_t runtimeConfigConsoleNode(void)
{
    /* 恒为广播 = 与「Flash 里没有有效记录」时一致。见文件头说明。 */
    return RUNTIME_CONFIG_CONSOLE_BROADCAST;
}

uint8_t runtimeConfigSetConsoleNode(uint8_t node)
{
    runtime_config_param_sink = node;
    return 0U;
}

uint8_t runtimeConfigSave(void)
{
    /* ⚠⚠ 恒返回 0，且**绝不碰 IAP 寄存器**。
     *   生产镜像里不存在任何擦写 Flash 的代码路径 —— 这是本门控的全部目的。
     *   绝不能在这里「顺手实现一下」或者改成读一下再判断：那等于把
     *   production 又变回能擦 Flash 的镜像。 */
    return 0U;
}

#endif /* ESC_RUNTIME_CONFIG_ENABLE */
