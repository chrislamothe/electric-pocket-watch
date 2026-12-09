#include <stdbool.h>
#pragma once

/* Screen-on loop (buttons, face switching, inactivity timeout) and the screen-off sleep/wake cycle
 * (BOOT wakes; PWR works only with the screen on). Never returns. */
void controller_run(void);

/* Power the board off through the PMIC when the battery is empty: below BATTLOG_EMPTY_MV at rest
 * (or the screen-on equivalent) on two readings in a row, never on USB. The boot check covers a
 * press of PWR on an empty battery: it shows the message and powers off again. */
void controller_check_empty_at_boot(void);

/* Settings > System > Power off: carried out by the screen-on loop, outside the display lock. */
void controller_request_power_off(void);
