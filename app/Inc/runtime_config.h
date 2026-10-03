/*
 * runtime_config.h - persistent, deliberately small runtime configuration
 *
 * The AM32 192-byte default_settings image remains the source of motor
 * parameters. This record only persists the node address selected by the
 * bench/debug console.
 */
#ifndef INC_RUNTIME_CONFIG_H_
#define INC_RUNTIME_CONFIG_H_

#include "nstdint.h"

#define RUNTIME_CONFIG_MAGIC0       0x52U
#define RUNTIME_CONFIG_MAGIC1       0x43U
#define RUNTIME_CONFIG_VERSION      1U
#define RUNTIME_CONFIG_NODE_MIN     1U
#define RUNTIME_CONFIG_NODE_MAX     2U
#define RUNTIME_CONFIG_FLASH_ADDRESS ((uint32_t)0xFFF800UL)
#define RUNTIME_CONFIG_PAGE_SIZE    512U
#define RUNTIME_CONFIG_RECORD_LEN   10U

/* Byte array deliberately avoids C251 natural-alignment differences. Offsets:
 * 0/1 magic, 2 version, 3 length, 4 node, 5 console node, 6/7 reserved,
 * 8/9 CRC16 LE.
 *
 * ⚠ byte 5 = "console sole talker"。这条控制总线（CN3）上**两颗 MCU 的 RX 并联**，
 *   两片都收到同一条命令、都回话，而 TX 经 BAT54 二极管或到同一根线 —— 两路信号
 *   会叠加成不可解析的波形。byte 5 让其中一颗成为**唯一发言者**（信标与回话都由它
 *   独自发出），另一颗彻底安静。0 = 两颗都发（单片台架的默认，也是广播值）。
 *
 * ⚠ 为什么占 5 这个字节：它原本就在「5..7 reserved」里，而 CRC16 覆盖 bytes 0..7，
 *   所以**不需要改 RECORD_LEN、不需要改 VERSION**，旧记录读出来 byte5=0xFF
 *   会被归一化成 0（= 两颗都发 = 旧行为），向后兼容。 */
typedef struct runtime_config_record {
    uint8_t bytes[RUNTIME_CONFIG_RECORD_LEN];
} runtime_config_record_t;

/* console node 的合法取值：0 = 广播（两颗都发言），1/2 = 只有该节点发言 */
#define RUNTIME_CONFIG_CONSOLE_BROADCAST  0U

extern uint8_t runtime_config_node;
extern uint8_t runtime_config_valid;

extern void runtimeConfigLoad(void);
extern uint8_t runtimeConfigSave(void);
extern void runtimeConfigRestoreDefaults(void);
extern uint8_t runtimeConfigIsValid(void);
extern uint8_t runtimeConfigNodeAddress(void);
extern uint8_t runtimeConfigSetNodeAddress(uint8_t node);
extern uint8_t runtimeConfigConsoleNode(void);
extern uint8_t runtimeConfigSetConsoleNode(uint8_t node);

#endif /* INC_RUNTIME_CONFIG_H_ */
