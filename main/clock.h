#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

/*
 * Clock service (v0.16): the watch's one authority for the time.
 *
 * MODEL. The time is an anchor - a UTC instant at an esp_timer instant, with an uncertainty - plus
 * the esp_timer time elapsed since. Awake, esp_timer runs on the 40 MHz crystal. Across light sleep
 * ESP-IDF bridges it from the internal RC sleep clock, whose error is removed with the calibration
 * record (clock_model.h: exact inverse, remainder carried). The libc clock is only a mirror.
 *
 * OWNERSHIP. One service task owns the RTC chip, applies references and writes the RTC. Network
 * code delivers measurements (overridden sntp_sync_time); the UI requests changes. Reads are
 * lock-free snapshots.
 *
 * SLEEP. clock_light_sleep() wraps esp_light_sleep_start(): it refuses while the service is in a
 * hardware transaction, takes the esp_timer stamps right around the call, and applies the
 * correction on return. No lock is held across sleep. Each sleep makes the time ESTIMATED.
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
 * uncertainty is unknown, shown on Settings > Time (not on the faces). Auto-calibration (setting,
 * off by default) may replace the record with a fit of past intervals only when the fit predicts the
 * newest interval better (held-out test).
 *
 * BACKGROUND SYNC. "Daily sync" setting, on by default: daily on the 1.75C, weekly on RTC boards,
 * saved network only (never open networks), only with the screen off. Every sync is a recorded
 * reference (history), so it measures the drift rather than hiding it.
 * AUTO-CALIBRATION. "Auto-calibrate" setting, on by default (1.75C only).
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
 * clock transaction runs; otherwise the result of esp_light_sleep_start(). */
esp_err_t clock_light_sleep(void);
/* Longest light sleep the clock allows from now: the sleep cap, and the scheduled sync when
 * with_sync (false while clock_background() is held back, or the overdue sync would cap every
 * sleep at zero). */
uint64_t clock_us_until_due(bool with_sync);
/* Screen-off housekeeping after a wake: starts the daily sync when it is on and due. */
void clock_background(void);

/* Manual setting (Settings > Time). Non-blocking; the RTC is written by the service shortly after.
 * shift: move the time by whole units (hours, minutes, days); when UNSET it starts from the
 * firmware build date at noon, marked approximate until the seconds are set.
 * zero_seconds: the user pressed as a reference clock showed :00 - a reference of +-1 s. */
void clock_manual_shift(int64_t delta_us);
void clock_manual_zero_seconds(void);

/* Calibration record back to the built-in default (history kept). */
void clock_cal_reset(void);

/* SNTP, used by net.c: arm before starting SNTP, then wait for the measurement; apply hands it to
 * the service and returns once it is applied (and the RTC written, on RTC boards). */
void clock_sntp_arm(void);
bool clock_sntp_wait_apply(int timeout_ms);
/* The SNTP time and the esp_timer instant it was received (clock_sntp_wait_apply uses it). */
bool clock_sntp_wait_sample(int timeout_ms, int64_t *utc_us, int64_t *mono_us);

void clock_summary(char *buf, size_t len);
/* CLOCKHIST lines for the USB log (Settings > System > Send log over USB). */
void clock_history_dump(void);
