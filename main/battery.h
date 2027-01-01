#pragma once

#include <stdbool.h>
#include <stddef.h>

/*
 * The attached battery: how much it holds, measured while it charges, the curve behind the percentage, learned
 * from the last run from full to empty in the battery log, and how fast it charges, for the percentage meanwhile
 * (battery_model.h has the methods). All are kept in NVS and dropped when the battery is changed.
 *
 * A charge counts when it starts below BM_START_MAX_PCT and runs to the charger's "done"; it may go on over a
 * restart (new firmware). The watch can be used meanwhile: the charger feeds the battery and the board apart.
 */

void battery_init(void);                    /* after battlog_init() and the boot record */
void battery_poll(bool usb);                /* from the controller's loops, as often as they run */
int battery_mah(void);                      /* what it holds, 0 = not measured yet */

size_t battery_summary(char *buf, size_t len);      /* line for Settings > System */
void battery_dump(void);                            /* BATTCURVE, BATTPACE and BATTCAP lines of the USB log */
