#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "tz.h"

/*
 * Clock service (v0.16): the watch's one authority for the time.
 *
 * MODEL. The time is an anchor - a UTC instant at an esp_timer instant, with an uncertainty - plus
 * the esp_timer time elapsed since. Awake, esp_timer runs on the 40 MHz crystal. Across light sleep
 * ESP-IDF bridges it from the internal RC sleep clock, whose error is removed with the calibration
 * record (clock_model.h: exact inverse, remainder carried). The libc clock is only a mirror.
 *
 * OWNERSHIP. One service task owns the RTC chip, applies references and writes the RTC. Network
 * code delivers measurements (net.c, ntp.c); the UI requests changes. Reads are lock-free snapshots.
 *
 * SLEEP. clock_light_sleep() wraps esp_light_sleep_start(): it refuses while the service is in a
 * hardware transaction or a time set by hand still has to go into the RTC, takes the esp_timer stamps
 * right around the call, and applies the correction on return. No lock is held across sleep. Each
 * sleep makes the time ESTIMATED.
 *
 * SOURCES.
 *   - RTC boards (1.75 / 1.75-B / 2.06): coarse RTC read before the first frame of every display
 *     wake, refined on the RTC's seconds rollover afterwards. No RTC polling on other wakes.
 *     The RTC is written only from a network or manual reference, verified.
 *   - 1.75C: sleeps capped at 30 s (the regime the calibration covers); references from network
 *     syncs and manual setting.
 *
 * CALIBRATION (1.75C). Every network or manual reference closes an interval that is checked against
 * the record and kept in a history (NVS, 32 entries). Two passes qualify the record; until then the
 * uncertainty is unknown, shown on Settings > Time (not on the faces). Auto-calibration ("Auto-calibrate"
 * setting, on by default) replaces the record with a fit of the last intervals whenever that fit
 * predicts the newest interval better (held-out test). On RTC boards it sets the RTC's trim instead, and
 * takes it back if the chip turns out not to follow it.
 *
 * BACKGROUND SYNC. "Auto sync" setting, on by default, every board: once a day with a clock chip, every 6 hours
 * without (1.75C); saved network only (never open networks), only with the screen off or dimmed on the charger;
 * more often at first, until the watch knows its own rate. Every sync is a recorded reference (history), so it
 * measures the drift rather than hiding it.
 */

#define CLOCK_AUTO_SYNC_DEFAULT 1
#define CLOCK_AUTO_CAL_DEFAULT  1

typedef enum { CLOCK_UNSET = 0, CLOCK_ESTIMATED, CLOCK_READY } clock_quality_t;
typedef enum {
    CLOCK_SRC_NONE = 0,
    CLOCK_SRC_RETAINED,
    CLOCK_SRC_RTC,
    CLOCK_SRC_NETWORK,
    CLOCK_SRC_MANUAL,
} clock_source_t;

/* After settings_init() and the I2C bus; reads the RTC and starts the service task. */
void clock_init(i2c_master_bus_handle_t bus);

/* Current UTC in microseconds; false when UNSET (value then meaningless). Lock-free. */
bool clock_utc_us(int64_t *out);
/* Local broken-down time; when UNSET fills 10:10:00 and returns false. */
bool clock_local(struct tm *out);
/* Time zone (Settings > Time, kept in NVS). A new one shows at once; the time itself (UTC) stays what it was. */
const tz_zone_t *clock_zone(void);
void clock_set_zone(const tz_zone_t *z);
void clock_local_at(const tz_zone_t *z, int64_t utc_s, struct tm *out);
clock_quality_t clock_quality(void);
clock_source_t clock_source(void);
uint32_t clock_generation(void);        /* changes on every re-anchor */
/* Current uncertainty (us); *known false when it cannot be bounded (uncalibrated sleep clock). */
int64_t clock_uncertainty_us(bool *known);
/* Set, but not demonstrably within a minute (Settings > Time shows it; the faces do not). */
bool clock_degraded(void);

/* Screen about to light: coarse RTC anchor (RTC boards; waits up to 300 ms), refine queued. */
void clock_display_wake(void);

/* Light sleep with the wake sources already configured. ESP_ERR_INVALID_STATE (not slept) while a
 * clock transaction runs or is due; otherwise the result of esp_light_sleep_start(). */
esp_err_t clock_light_sleep(void);
/* Before the power is cut (true): waits for a transaction with the RTC chip to end and lets no new one start.
 * The RTC runs on: cut off in the middle of an access it would hold its counters, in the middle of a write
 * it would stay stopped. False: the power stayed on after all. Same task for both calls. */
void clock_rtc_hold(bool hold);
/* Longest light sleep the clock allows from now (sleep cap, scheduled sync). The caller must run
 * clock_background() after each wake: an overdue sync that never starts caps every sleep at zero. */
uint64_t clock_us_until_due(void);
/* Screen-off housekeeping after a wake: starts the automatic sync when it is on and due. */
void clock_background(void);
int clock_auto_sync_hours(void);        /* how far apart they are once the watch knows its rate */
/* A reading of the temperature while asleep (0.1 C, INT16_MIN = none): the history keeps the mean of each interval. */
void clock_note_temp(int16_t c10);

/* Manual setting (Settings > Time). Non-blocking; the RTC is written by the service shortly after.
 * shift: move the time by whole units (hours, minutes, days); when UNSET it starts from the
 * firmware build date at noon, marked approximate until the seconds are set.
 * zero_seconds: the user pressed as a reference clock showed :00 - a reference of +-1 s. */
void clock_manual_shift(int64_t delta_us);
void clock_manual_zero_seconds(void);

/* Calibration record back to the built-in default (history kept). */
void clock_cal_reset(void);

/* Network time (net.c): UTC at an esp_timer instant, with its uncertainty. Returns once the service has
 * applied it (and written the RTC, on RTC boards: up to ~2.5 s). */
bool clock_apply_network(int64_t utc_us, int64_t mono_us, int64_t unc_us);

void clock_summary(char *buf, size_t len);
/* CLOCKHIST lines for the USB log (Settings > System > Send log over USB). */
void clock_history_dump(void);
