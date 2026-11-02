/*
 * version.h
 *
 *  Created on: 2024年12月19日
 *      Author: 17263
 */

#ifndef INC_VERSION_H_
#define INC_VERSION_H_

#define VERSION_MAJOR 2
#define VERSION_MINOR 18

/* The VERSION numbers above still describe this port's own release line, but
 * the EEPROM layout version is AM32's: 2.21 uses EEPROM_VERSION 4, and the
 * settings struct in firmware/Mcu/8051u/Inc/eeprom.h now carries the 2.21 field
 * layout for bytes 5-16 (previously the 2.18 layout, EEPROM_VERSION 2).
 *
 * main() compares this against the stored byte and, when it is larger, keeps
 * the migrated values in RAM only -- it never writes flash automatically.  A
 * part carrying a 2.18/EEPROM_VERSION 2 sector therefore stays untouched at
 * boot and simply keeps running with the old bytes reinterpreted.  Upstream
 * 2.21 behaves the same way: loadEEpromSettings() sees eeprom_version < 3 and
 * overwrites the whole 5-16 block with its own defaults (Src/main.c:605-617).
 *
 * Consequence, deliberately not "fixed" here: a 2.18 sector that is NOT blank
 * will now be read with the 2.21 meanings, and on this port nothing rewrites
 * it.  Changing the byte alone does not migrate the settings; see the migration
 * note in loadEEpromSettings(). */
#define EEPROM_VERSION 4

#endif /* INC_VERSION_H_ */
