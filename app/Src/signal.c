#include "targets.h"
#if !ESC_MINIMAL_ENGINE
#include "main.h"
#include "signal.h"
#include "peripherals.h"
volatile uint8_t inputSet=0;
static uint8_t signal_seen=0;
void signalSetInput(uint16_t input_us)
{
    uint16_t accepted;
    esc_irq_state_t irq_state;
    if(driverFaultPresent()) return;
    if(input_us==0U) accepted=0;
    else if(input_us<1000U) accepted=1000U;
    else if(input_us>2000U) accepted=2000U;
    else accepted=input_us;
    ESC_IRQ_SAVE(irq_state);
    newinput=accepted;
    inputSet=1;
    signal_seen=1;
    signaltimeout=0;
    ESC_IRQ_RESTORE(irq_state);
}
void signalResetTimeout(void)
{
    esc_irq_state_t irq_state;
    ESC_IRQ_SAVE(irq_state);
    if(signal_seen) signaltimeout=0;
    ESC_IRQ_RESTORE(irq_state);
}
void signalLockout(void)
{
    esc_irq_state_t irq_state;
    ESC_IRQ_SAVE(irq_state);
    signal_seen=0;
    newinput=0;
    signaltimeout=0xFFFFU;
    inputSet=0;
    ESC_IRQ_RESTORE(irq_state);
}
void signalTimeoutTick(void)
{
    esc_irq_state_t irq_state;
    ESC_IRQ_SAVE(irq_state);
    if(signal_seen && signaltimeout<0xFFFFU) signaltimeout++;
    ESC_IRQ_RESTORE(irq_state);
}
void detectInput(void) { inputSet=1; }
uint16_t signalGetInput(void)
{
    uint16_t value;
    esc_irq_state_t irq_state;
    ESC_IRQ_SAVE(irq_state);
    value=newinput;
    ESC_IRQ_RESTORE(irq_state);
    return value;
}
#endif /* !ESC_MINIMAL_ENGINE */
