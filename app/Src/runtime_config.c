/*
 * runtime_config.c - persistent node address in the last 512-byte IAP page
 *
 * The record is intentionally independent from EEprom_t. Motor parameters
 * still come from the compile-time default_settings[192] image.
 */
#include "runtime_config.h"
#include "main.h"
#include "targets.h"
#include "eeprom.h"
#include "peripherals.h"
#include "string.h"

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
