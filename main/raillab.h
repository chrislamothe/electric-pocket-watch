#pragma once

#include <stdbool.h>
#include "driver/i2c_master.h"

/*
 * Rail test (2.06 only): which AXP2101 output feeds the load that drains the 2.06 at ~2.5 %/h while
 * the ESP32 is in light sleep 99.9 % of the time (1.75C, same register settings: ~0.55 %/h).
 *
 * Started from Settings > System > Rail test. Rotates 45-minute blocks: a baseline block (nothing
 * cut) between each block that switches ONE output off for the whole screen-off time. DCDC1 (the
 * ESP32's 3.3 V) is never touched. Every screen wake turns all outputs back on, re-parks the
 * accelerometer and audio chips and fully re-initialises the panel (as after deep standby), so the
 * watch stays usable; the block's screen-on seconds are recorded so they can be discounted.
 *
 * Each block keeps: output, start/end battery voltage and gauge, minutes, screen-on seconds,
 * share asleep, and whether the panel came back at the next wake. RAILLAB lines in the USB log
 * (kept in NVS, so they survive a dead battery). The test stops itself after the last block.
 */
void raillab_init(i2c_master_bus_handle_t bus);
bool raillab_supported(void);
bool raillab_active(void);
bool raillab_start(void);    /* false: not started (status says why) */
void raillab_stop(void);
void raillab_screen_off(void);  /* after the panel is in standby */
void raillab_screen_on(void);   /* before the panel is woken */
void raillab_tick(void);        /* screen-off housekeeping wake: block bookkeeping */
void raillab_dump(void);
const char *raillab_status(void);
