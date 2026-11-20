/*
 * bootapp_main.c
 *
 * Fail-closed entry for the experimental BootApp compile profile.
 *
 * This slice proves the project/build boundary only.  The image has no UART,
 * no IAP, no boot window, no jump/reset and no output path, so main() can do
 * nothing useful: it starts the maintenance entry with the all-zero
 * placeholder identity (the gate refuses every operation) and idles.
 *
 * Do not flash this image and do not treat it as a product entry.  A later
 * slice owns identity provisioning, the transport, durable callbacks and the
 * reset/jump decision.
 */

#include "bootapp_maintenance.h"

void main(void)
{
    /* Null UID selects the all-zero placeholder identity; LOCK, ENTER, ERASE,
     * DATA, VERIFY, RUN and EXIT are all refused. */
    bootapp_maintenance_init(ESC_BUS_NODE_ADDRESS, 0);

    for (;;) {
        /*
         * No watchdog, timer or transport is configured in this profile.
         * Querying the gate keeps the idle loop observable and cannot restore
         * normal control.
         */
        (void)bootapp_maintenance_force_zero();
    }
}
