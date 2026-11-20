/*
 * bootapp_maintenance.c
 *
 * C251-side maintenance entry.  See bootapp_maintenance.h for the boundary
 * and the list of things this module deliberately does not do.  This
 * translation unit performs no I/O and touches no MCU register.
 */

#include "bootapp_maintenance.h"

static escbus_rx_t bootAppMaintenanceRx;
static escbus_frame_t bootAppMaintenanceFrame;
static uint8_t bootAppMaintenanceNode;
static uint8_t bootAppMaintenanceReady;

void bootapp_maintenance_init(uint8_t local_node, const uint8_t local_uid[7])
{
    escbus_rx_reset(&bootAppMaintenanceRx);
    bootAppMaintenanceNode = local_node;
    /*
     * Null ops select the adapter's own failing stubs: the safe-output
     * confirmation and every flash operation return FAILED, so LOCK, ERASE,
     * DATA, VERIFY, RUN and EXIT can never be acknowledged as accepted.
     */
    escupdate_maint_adapter_init(local_node, local_uid, 0);
    bootAppMaintenanceReady = 1u;
}

bootapp_maintenance_result_t bootapp_maintenance_feed(uint8_t byte,
                                                      escbus_maint_ack_t *ack)
{
    escbus_status_t status;
    escupdate_maint_adapter_result_t result;

    if (bootAppMaintenanceReady == 0u) {
        return BOOTAPP_MAINTENANCE_NONE;
    }
    status = escbus_feed(&bootAppMaintenanceRx, byte, &bootAppMaintenanceFrame,
                         bootAppMaintenanceNode);
    if (status != ESCBUS_OK) {
        return BOOTAPP_MAINTENANCE_NONE;
    }
    if (ack == 0) {
        return BOOTAPP_MAINTENANCE_IGNORED;
    }
    result = escupdate_maint_adapter_handle(&bootAppMaintenanceFrame, ack);
    if (result == ESCUPDATE_MAINT_ADAPTER_ACK) {
        return BOOTAPP_MAINTENANCE_ACK;
    }
    return BOOTAPP_MAINTENANCE_IGNORED;
}

void bootapp_maintenance_reset(void)
{
    escbus_rx_reset(&bootAppMaintenanceRx);
    escupdate_maint_adapter_reset();
}

void bootapp_maintenance_link_lost(void)
{
    escupdate_maint_adapter_link_lost();
}

uint8_t bootapp_maintenance_normal_allowed(void)
{
    return escupdate_maint_adapter_normal_allowed();
}

uint8_t bootapp_maintenance_telemetry_allowed(void)
{
    return escupdate_maint_adapter_telemetry_allowed();
}

uint8_t bootapp_maintenance_force_zero(void)
{
    return escupdate_maint_adapter_force_zero();
}
