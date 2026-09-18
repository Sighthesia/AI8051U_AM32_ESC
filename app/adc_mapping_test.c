#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#define _MCU_H
#define MAIN_H
#define INC_FUNCTIONS_H_
#define xdata
#define P0 0
#define P1 1
#define GPIO_ModePin_0 0x01
#define GPIO_ModePin_6 0x40
#define GPIO_Mode_AIN 1

#include "targets.h"

static uint8_t ADC_POWER;
static uint8_t RESFMT;
static uint8_t ADCCFG;
static uint8_t ADCTIM;
static uint8_t DMA_ADC_RXAH;
static uint8_t DMA_ADC_RXAL;
static uint8_t DMA_ADC_CFG2;
static uint8_t DMA_ADC_CHSW0;
static uint8_t DMA_ADC_CHSW1;
static uint8_t DMA_ADC_AMT;
static uint8_t DMA_ADC_AMTH;
static uint8_t DMA_ADC_ITVH;
static uint8_t DMA_ADC_ITVL;
static uint8_t DMA_ADC_CFG;
static uint8_t DMA_ADC_CR;
static uint8_t configured[2];

static void gpio_mode_set(uint8_t port, uint8_t pins, uint8_t mode)
{
    assert(port < 2);
    assert(mode == GPIO_Mode_AIN);
    configured[port] |= pins;
}

static void delayMillis(uint32_t delay)
{
    assert(delay == 5);
}

#include "Mcu/8051u/Src/adc.c"

int main(void)
{
    assert(VOLTAGE_ADC_CHANNEL == 1UL);
    assert(CURRENT_ADC_CHANNEL == 0x4000UL);
    ADC_Init();
    assert(configured[0] == 0x40);
    assert(configured[1] == 0x01);
    assert(DMA_ADC_CHSW0 == 0x01);
    assert(DMA_ADC_CHSW1 == 0x40);
    assert(ADC_POWER == 1 && RESFMT == 1);
    assert(DMA_ADC_CFG == 0);
    assert(DMA_ADC_CR == 0xC0);
    adc_dma_buffer[65] = 1234;
    adc_dma_buffer[131] = 2345;
    ADC_DMA_Callback();
    assert(ADC_raw_volts == 1234);
    assert(ADC_raw_current == 2345);
    puts("adc mapping: all tests passed (mock registers)");
    return 0;
}
