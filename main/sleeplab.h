#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

/*
 * Sleep test (1.75 / 1.75-B and 2.06; LAB: remove when the drain is found, see docs/CLEANUP.md).
 *
 * Both boards draw several times the 1.75C's ~3 mA with the screen off, and lose almost nothing
 * when powered off: the extra load runs only while the PMIC supplies are on, and the rail test
 * showed it is not on any switchable output except DCDC1 (3.3 V: ESP32, flash, PSRAM, display
 * logic, touch, RTC, SD slot).
 *
 * Started from Settings > System > Start sleep test. A baseline block between each test block,
 * each test block twice (0.16.10, rails; 2.06: ~1 h blocks, about 11 h; 1.75 / 1.75-B: ~3 h
 * blocks, about 27 h):
 *   base      normal light sleep (panel in deep standby, touch asleep)
 *   dcdc-off  light sleep with the PMIC's DCDC2-4 off (0.68 / 0.9 / 1.2 V, unused at 3.3 V logic);
 *             back on at the block's end or a screen wake
 *   deep      ESP32 deep sleep for the whole block (panel in deep standby, touch asleep, output
 *             pins held); a timer ends it, BOOT ends it early (the watch restarts, about 3 s); its
 *             end reading is taken after one minute of light sleep
 *   bare      (2.06 only) deep sleep with every switchable rail off: DCDC2-4 and all nine LDOs,
 *             only DCDC1 (3.3 V) left; panel reset held low, touch as in deep. The rails come back first
 *             thing at the restart (sleeplab_early). What is left is DCDC1's own load.
 * 0.16.9 (2.06): lcd-hold (panel held in reset) and fresh (panel re-initialised into standby at
 * every screen-off) drained like base, and so did ESP32 deep sleep.
 * The variant applies only while the screen is off; a screen wake undoes it. Automatic time sync
 * waits while the test runs; block lengths are timed on the monotonic clock. Below 3.68 V at rest
 * the test pauses between blocks (results kept) and resumes after a charge to 95%+ and unplugging,
 * from the baseline block before the next test block.
 *
 * Each block keeps its start/end time (UTC), battery voltage and gauge, screen-on seconds, share
 * asleep and whether USB power was seen. SLEEPLAB lines in the USB log, kept in NVS. The battery
 * readings at both ends of every block are taken with the ESP32 awake and the display off (a
 * screen-off housekeeping wake, or early boot after the deep-sleep block), so they compare.
 */
void sleeplab_early(i2c_master_bus_handle_t bus);  /* right after the I2C bus, before the display */
void sleeplab_init(void);                           /* after the PMIC, clock and battery log */
bool sleeplab_supported(void);
bool sleeplab_active(void);
bool sleeplab_quiet_boot(void);  /* woken by the deep-sleep block's timer: no screen, no Wi-Fi */
bool sleeplab_start(void);       /* false: not started (status says why) */
void sleeplab_stop(void);
void sleeplab_screen_off(void);  /* after the panel is in standby; may not return (deep block) */
void sleeplab_screen_on(void);   /* before the panel is woken */
void sleeplab_tick(void);        /* screen-off housekeeping wake; may not return (deep block) */
uint64_t sleeplab_us_until_due(void);  /* next wake the test needs (deep block's settle minute) */
void sleeplab_dump(void);
int sleeplab_hours(void);         /* the whole test's length, rounded */
const char *sleeplab_status(void);
