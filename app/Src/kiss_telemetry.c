/*
 * kiss_telemetry.c —— KISS ESC 遥测包（**发送**方向）
 *
 * 上游蓝本：docs/ref/AM32/Src/kiss_telemetry.c
 * 归属：代理 B（AM32 源移植层）。
 *
 * ⚠⚠ 这不是本板收帧的格式。收帧解析器在 app/Src/esc_serial.c，
 *   本文件只被 main.c 用来「打包待发送的遥测/信息帧」，
 *   并且**只借 functions.c 的 get_crc8()**。
 *
 * 与上游的差异（都是 C251 语法适配，帧内容逐字节一致）：
 *   1. aTxBuffer 的 __attribute__((aligned(4))) 去掉（GCC 扩展）。
 *      aTxBuffer 放 xdata（49 字节），XRAM 有 32KB，xdata 段天然满足
 *      任何对齐要求，对 UART 发送没有任何影响。
 *   2. kiss_telem_pkt_t 去掉 __attribute__((packed))：9 个 uint8_t 成员
 *      本来就没有填充字节，packed 是空操作。
 *   3. for 循环变量提到块首（C90）。
 */
#include "kiss_telemetry.h"
#include "eeprom.h"
#include "functions.h"
#include "nstdint.h"
#include "common.h"   /* 必须最后：里面有对 targets.h 的 #undef */

uint8_t xdata aTxBuffer[49];
uint8_t nbDataToTransmit = 49;

void makeTelemPackage(int8_t temp, uint16_t voltage, uint16_t current,
                      uint16_t consumption, uint16_t e_rpm)
{
    kiss_telem_pkt_t *telem_pkt;
    int i;

    /* ⚠ 必须先清零再填，否则 sizeof(结构体) 与实际写入长度不一致时
     * 会把上一次的信息帧残留在包里。上游靠 aTxBuffer 的 .aligned(4)
     * 隐含保证静态清零，C251 的 xdata 段不做这件事。 */
    for (i = 0; i < 49; i++) {
        aTxBuffer[i] = 0;
    }

    telem_pkt = (kiss_telem_pkt_t *)&aTxBuffer[0];

    telem_pkt->temperature = temp;

    /* 电压，单位 0.01V */
    telem_pkt->voltage_h = (uint8_t)((voltage >> 8) & 0xFF);
    telem_pkt->voltage_l = (uint8_t)(voltage & 0xFF);

    /* 电流，单位 0.01A */
    telem_pkt->current_h = (uint8_t)((current >> 8) & 0xFF);
    telem_pkt->current_l = (uint8_t)(current & 0xFF);

    /* 累计电流消耗，单位 mAh */
    telem_pkt->consumption_h = (uint8_t)((consumption >> 8) & 0xFF);
    telem_pkt->consumption_l = (uint8_t)(consumption & 0xFF);

    /* eRPM × 100，包里 1 代表 100 eRPM */
    telem_pkt->erpm_h = (uint8_t)((e_rpm >> 8) & 0xFF);
    telem_pkt->erpm_l = (uint8_t)(e_rpm & 0xFF);

    telem_pkt->crc = get_crc8((uint8_t *)telem_pkt, (uint8_t)(sizeof(kiss_telem_pkt_t) - 1));
}

void makeInfoPacket(void)
{
    int i;

    for (i = 0; i < 48; i++) {
        aTxBuffer[i] = eepromBuffer.buffer[i];
    }
    aTxBuffer[48] = get_crc8(aTxBuffer, 48);
}
