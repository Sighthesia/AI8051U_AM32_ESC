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
 * 0/1 magic, 2 version, 3 length, 4 node, 5..7 reserved, 8/9 CRC16 LE. */
typedef struct runtime_config_record {
    uint8_t bytes[RUNTIME_CONFIG_RECORD_LEN];
} runtime_config_record_t;

extern uint8_t runtime_config_node;
extern uint8_t runtime_config_valid;

extern void runtimeConfigLoad(void);
extern uint8_t runtimeConfigSave(void);
extern void runtimeConfigRestoreDefaults(void);
extern uint8_t runtimeConfigIsValid(void);
extern uint8_t runtimeConfigNodeAddress(void);
extern uint8_t runtimeConfigSetNodeAddress(uint8_t node);

#endif /* INC_RUNTIME_CONFIG_H_ */
