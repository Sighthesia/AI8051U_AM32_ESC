/*
 * runtime_config.h - persistent, deliberately small runtime configuration
 *
 * The AM32 192-byte default_settings image remains the source of motor
 * parameters. This record only persists the node address selected by the
 * bench/debug console.
 *
 * ------------------------------------------------------------------ *
 * 门控契约（实现见 app/Src/runtime_config.c，profile 见
 * app/Inc/esc_image_profile.h 的 ESC_RUNTIME_CONFIG_ENABLE）
 *
 * 下面这一组声明在 ESC_RUNTIME_CONFIG_ENABLE=0 与 =1 时**都必须成立**，
 * 只有实现不同：
 *
 *   ESC_RUNTIME_CONFIG_ENABLE=1  读/校验/写最后一页 Flash。
 *   ESC_RUNTIME_CONFIG_ENABLE=0  编译期桩：
 *       runtimeConfigNodeAddress()   恒返回 ESC_NODE_ADDRESS
 *       runtimeConfigSave()          恒返回 0，且一个 IAP 寄存器都不碰
 *       runtimeConfigConsoleNode()   恒返回「广播」
 *       runtimeConfigIsValid()       恒返回 0
 *
 * ⚠ 为什么这个接口**不许被 #if 掉**：esc_serial.c（取本机 eRPM 字节、
 *   自检报告里的 node=）与 main.c（遥测/ESC_INFO 的发送闸门）在 production
 *   档里照常编译，仍然调用 runtimeConfigNodeAddress() /
 *   runtimeConfigConsoleNode()。把桩函数删掉只会让 production 链接失败，
 * 或者更糟 —— 让人顺手把「调用点」也 #if 掉，于是节点号退化成散落各处的
 *   魔数。**换 profile 时的正确做法是改 runtime_config.c 的实现，不是改这里。**
 *
 * ⚠ RUNTIME_CONFIG_FLASH_ADDRESS 与 app/Inc/targets.h 的 EEPROM_START_ADD
 *   是同一个 0xFFF800。这里不冲突的唯一原因是 eeprom.c 刻意忽略 add 参数
 *   （AM32 电机参数是编译期常量，save_flash_nolib() 是空函数）。若哪天恢复
 *   真正的参数 EEPROM，两条路径会互相擦除 —— 那时必须先把本页让出来。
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
