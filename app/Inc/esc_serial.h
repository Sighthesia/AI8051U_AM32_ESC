#ifndef INC_ESC_SERIAL_H_
#define INC_ESC_SERIAL_H_

#include "main.h"

#define ESC_SERIAL_THROTTLE_LEN 9U

void escSerialInit(void);
void escSerialPoll(void);
void escSerialOnRxByte(uint8_t byte);
bit escSerialTakeThrottle(uint16_t *input_us);
bit escSerialCommandIsForNode(uint8_t address);
void escSerialReply(const char *text);

#endif /* INC_ESC_SERIAL_H_ */
