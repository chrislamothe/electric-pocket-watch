#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Clock model: the arithmetic of the clock service, with no ESP-IDF, OS or hardware dependency, so
 * it is tested on the host (tests/host). Times are signed 64-bit microseconds; rates are in parts
 * per billion (ppb; 1 ppm = 1000 ppb).
 *
 * SLEEP CORRECTION. Across light sleep esp_timer is advanced by the sleep clock (RC oscillator),
 * which runs at (1 + e) times the true rate. A sleep that esp_timer reports as B lasted
 * T = B / (1 + e); the correction T - B is applied with the exact inverse and an integer remainder
 * carried to the next sleep, so no rounding error accumulates over many short sleeps.
 *
 * CALIBRATION RECORD. e and its spread come from a versioned record tied to a configuration
 * fingerprint (board, sleep-clock source, sleep cap, SDK, firmware minor version): a record measured
 * under another configuration is not used. States:
 *   CANDIDATE  - used for correction, accuracy not demonstrated on this configuration:
 *                the displayed uncertainty is unknown.
 *   QUALIFIED  - two consecutive reference intervals agreed with it within its stated bound.
 * With auto-calibration on, every reference offers a candidate fitted from the last few intervals. It
 * replaces the record only when it predicts the newest interval, which the fit did not see, better
 * than the record does. The default is one watch's value and other chips differ by hundreds of ppm, so a
 * new watch relies on this: clock.c syncs after 1, 2, 4... hours until a record is qualified.
 */

#define CM_PPB                  1000000000LL
#define CM_CAL_VERSION          1
#define CM_MAX_ERR_PPB          100000000           /* |e| <= 10 %: anything larger is a fault */
#define CM_AWAKE_PPB            20000               /* esp_timer on the 40 MHz crystal, awake: 20 ppm bound */
#define CM_MIN_OBS_SLEEP_US     (30LL * 60 * 1000000)    /* sleep in an interval before it can judge a record */
#define CM_MAX_OBS_NOISE_PPB    40000               /* ... and the references must place its rate this well */
#define CM_MAX_OFF_PPB          5000000             /* further from the record than this is no clock error */
#define CM_QUALIFY_PASSES       2
#define CM_FIT_MAX_OBS          4                   /* newest intervals used for a candidate fit: days, not weeks */
#define CM_MIN_SD_PPB           10000               /* a stored record below this is not valid */
#define CM_FIT_MIN_SD_PPB       25000               /* the rate moves this much from day to day (docs/TIMEKEEPING.md) */
#define CM_FIT_ONE_SD_PPB       60000               /* fitted from a single interval */
#define CM_MAX_SD_PPB           300000
#define CM_DEGRADED_US          (60LL * 1000000)    /* shown as approximate above this uncertainty */

typedef enum { CM_CAL_NONE = 0, CM_CAL_CANDIDATE = 1, CM_CAL_QUALIFIED = 2 } cm_cal_state_t;
typedef enum { CM_CAL_SRC_DEFAULT = 0, CM_CAL_SRC_FITTED = 1 } cm_cal_src_t;

typedef struct {
    uint16_t version;
    uint16_t state;            /* cm_cal_state_t */
    uint32_t fingerprint;
    int32_t err_ppb;           /* sleep-clock error e: + = esp_timer runs fast across sleep */
    int32_t sd_ppb;            /* 1-sigma spread of e between intervals */
    uint16_t passes;           /* consecutive validations passed */
    uint16_t source;           /* cm_cal_src_t */
    uint32_t check;            /* cm_cal_seal() */
} cm_cal_t;

/* One interval between two references with no other reference in between. */
typedef struct {
    int64_t sleep_us;          /* esp_timer time spent in light sleep (as bridged) */
    int64_t awake_us;          /* esp_timer time awake */
    int64_t raw_err_us;        /* uncorrected esp_timer elapsed minus reference elapsed: + = fast */
    int64_t ref_unc_us;        /* uncertainty of the two references together */
    uint32_t fingerprint;
} cm_obs_t;

typedef enum { CM_VAL_SKIP = 0, CM_VAL_PASS, CM_VAL_FAIL } cm_val_t;

/* FNV-1a 32-bit: configuration fingerprints and record checks. */
uint32_t cm_hash(const void *data, size_t len, uint32_t seed);

/* Record integrity: seal before storing, check after loading. */
void cm_cal_seal(cm_cal_t *c);
bool cm_cal_valid(const cm_cal_t *c);

/* Correction (true - bridged) for one sleep that esp_timer reports as bridged_us; *rem carries the
 * division remainder between calls (start at 0). */
int64_t cm_sleep_correction_us(int64_t bridged_us, int32_t err_ppb, int64_t *rem);

/* Uncertainty added by one sleep under a record (2-sigma bound, rounded up). */
int64_t cm_sleep_unc_us(int64_t bridged_us, int32_t sd_ppb);

/* Uncertainty added by elapsed esp_timer time at the awake bound (rounded up). */
int64_t cm_elapsed_unc_us(int64_t elapsed_us);

/* Raw error the record predicts for an interval: bridged sleep x e / (1 + e). */
int64_t cm_predicted_err_us(const cm_obs_t *o, int32_t err_ppb);

/* Could a sleep clock be this far off? False: a time zone change or a mistake by hand, not drift. */
bool cm_plausible(const cm_obs_t *o, int32_t err_ppb);

/* Does the interval agree with the record? SKIP when it cannot judge: too little sleep for its
 * references, or another configuration. */
cm_val_t cm_validate(const cm_cal_t *c, const cm_obs_t *o);

/* Apply a validation result to the record's lifecycle; returns true if the record changed. */
bool cm_cal_note(cm_cal_t *c, cm_val_t v);

/* Sleep-weighted fit of e over usable intervals of configuration fp (newest CM_FIT_MAX_OBS of
 * obs[0..n), oldest first). sd from their spread, bounded to [CM_FIT_MIN_SD_PPB, CM_MAX_SD_PPB];
 * CM_FIT_ONE_SD_PPB when there is only one. */
bool cm_fit(const cm_obs_t *obs, int n, uint32_t fp, int32_t *err_ppb, int32_t *sd_ppb);

/* Held-out promotion: fit on obs[0..n-1), test on obs[n-1]. If the candidate predicts that interval
 * better than *cur (and *cur misses it by more than the references could explain), writes a new record to
 * *out and returns true. When the held-out interval is within the candidate's bound it then joins the
 * fit and counts as one pass (a qualified *cur hands that on); otherwise the record is the candidate as
 * tested. */
bool cm_promote(const cm_cal_t *cur, const cm_obs_t *obs, int n, cm_cal_t *out);

/* Shown as approximate? */
bool cm_degraded(bool unc_known, int64_t unc_us);

/*
 * RTC TRIM (1.75 / 1.75-B / 2.06). The PCF85063's crystal runs at its own rate: -23 ppm on a
 * 2.06 and -35 ppm on a 1.75-B (sync history, Dec 2026), against the 25 ppm the firmware assumed.
 * Its offset register adds or removes clock pulses: in MODE 1 one LSB is 4.069 ppm, corrected every
 * 4 minutes, two's complement -64..+63; a positive value slows the clock (NXP PCF85063A, Offset
 * register and calibration example). The rate is measured from network checks: each one compares the
 * time the RTC kept since the last network-sourced RTC write with the network time.
 *
 * Rates here are the RTC's own rate (no trim) in ppb, + = fast. An interval measured with trim code c
 * observed err/span = rate - c x step, so rate = err/span + c x step.
 *
 * On a 1.75-B the trim held: code -9, +0.4 s after 6.3 days (Dec 2026), 19 s without it. The learning trusts
 * the register, though: on a chip that did not follow it, every check would ask for more trim in the wrong
 * direction. So the effect is measured as well (cm_rtc_follows), and a trim that does not do what it
 * should goes back to 0.
 *
 * That rate can change. A 2.06 went from -23 to -79 ppm (-55 with code -6) when its battery was changed: about as
 * much as the chip's other load capacitors would make, and it can come up with those after such a change
 * (clock_rtc.h). 0.19.5 compared the checks before and after it, saw a trim that works backwards, and switched it
 * off. So checks are compared only within one power session of the chip (run), and the newest check says which
 * rate holds now, as soon as one more agrees with it.
 */
#define CM_RTC_STEP_PPB        4069                /* one offset LSB, MODE 1 */
#define CM_RTC_CODE_MIN        (-64)
#define CM_RTC_CODE_MAX        63
#define CM_RTC_CODE_UNKNOWN    (-128)              /* register not read: interval not usable */
#define CM_RTC_MIN_SPAN_S      (3LL * 3600)        /* shorter intervals: network noise dominates (0.05 s: 5 ppm) */
#define CM_RTC_MIN_TOTAL_S     (12LL * 3600)
#define CM_RTC_FIT_MAX         10                  /* newest usable intervals */
#define CM_RTC_OUTLIER_PPB     15000               /* further apart: lost time or another rate, not drift */
#define CM_RTC_MAX_PPB         200000              /* larger is a fault, not a crystal */
#define CM_RTC_UNTRIMMED_PPB   80000               /* rate bound before a fit: two units measured, -23 and -36 ppm */
#define CM_RTC_MIN_BOUND_PPB   5000                /* what a crystal does with the temperature */
#define CM_RTC_JUDGE_PPB       16000               /* a trim step smaller than this (4 codes) shows nothing */
#define CM_RTC_NEAR            4                   /* neighbours that each check is compared with */

typedef struct {
    int64_t span_s;            /* since the RTC was written from the network */
    int64_t err_us;            /* time the RTC kept minus network time: - = slow */
    int8_t code;               /* trim code in effect over the interval, or CM_RTC_CODE_UNKNOWN */
    uint8_t run;               /* power session of the RTC: another number after it lost its power */
} cm_rtc_obs_t;

/* Span-weighted RTC rate over the newest CM_RTC_FIT_MAX usable intervals of obs[0..n) (oldest first): those that
 * agree with the newest one if the one before it does, or most of them do (the rate that holds now), else those near
 * the median (the newest one lost time, or is the first at a new rate: the next one will tell). Needs two intervals
 * and CM_RTC_MIN_TOTAL_S. *used = intervals kept.
 * obs[0..since) were made with other registers: they count only where they agree with the newest one after that. */
bool cm_rtc_fit(const cm_rtc_obs_t *obs, int n, int since, int32_t *rate_ppb, int32_t *sd_ppb, int *used);

/* Does the RTC follow its offset register? Each check is compared with the few before it in the same power session
 * that were made at a clearly different code: the rate must have moved at least half as far as the register says.
 * False when three quarters of the comparisons fail, over two checks or more: one bad check decides nothing. */
bool cm_rtc_follows(const cm_rtc_obs_t *obs, int n);

/* All of it together: what the checks say, and the trim to use from here on. */
typedef struct {
    bool ok;                   /* rate_ppb and sd_ppb are valid (cm_rtc_fit) */
    bool follows;              /* cm_rtc_follows; if not, only checks without trim count and code is 0 */
    bool newest_ok;            /* the newest interval agrees with the rate. If not - lost time, a changed
                                * crystal, a trim without effect - check again soon */
    int32_t newest_ppb;        /* the RTC's own rate by that interval alone */
    int32_t rate_ppb, sd_ppb;
    int used;
    int code;                  /* valid when ok, or when the RTC does not follow */
} cm_rtc_state_t;
cm_rtc_state_t cm_rtc_judge(const cm_rtc_obs_t *obs, int n, int since);

/* Trim code that cancels rate_ppb (nearest step, clamped). */
int cm_rtc_code(int32_t rate_ppb);

/* Rate bound for the time the RTC keeps with code applied: the residual rate plus 2 sd or
 * CM_RTC_MIN_BOUND_PPB, whichever is more; CM_RTC_UNTRIMMED_PPB without a fit. */
int32_t cm_rtc_bound_ppb(bool fitted, int32_t rate_ppb, int32_t sd_ppb, int code);
/* The same from all that is known: no better than the newest interval while that one does not fit. */
int32_t cm_rtc_state_bound_ppb(const cm_rtc_state_t *s, int code);
