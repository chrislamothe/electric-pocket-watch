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
 * The record is never changed by an online learner. With auto-calibration on (opt-in), a candidate
 * fitted from past reference intervals replaces it only when it predicts the newest interval, which
 * the fit did not see, better than the current record does.
 */

#define CM_PPB                  1000000000LL
#define CM_CAL_VERSION          1
#define CM_MAX_ERR_PPB          100000000           /* |e| <= 10 %: anything larger is a fault */
#define CM_AWAKE_PPB            20000               /* esp_timer on the 40 MHz crystal, awake: 20 ppm bound */
#define CM_MIN_OBS_SLEEP_US     (2LL * 3600 * 1000000)   /* sleep in an interval before it can judge a record */
#define CM_QUALIFY_PASSES       2
#define CM_FIT_MAX_OBS          8                   /* newest intervals used for a candidate fit */
#define CM_MIN_SD_PPB           10000               /* never claim better than 10 ppm */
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

/* Does the interval agree with the record? SKIP when too little sleep or another configuration. */
cm_val_t cm_validate(const cm_cal_t *c, const cm_obs_t *o);

/* Apply a validation result to the record's lifecycle; returns true if the record changed. */
bool cm_cal_note(cm_cal_t *c, cm_val_t v);

/* Sleep-weighted fit of e over usable intervals of configuration fp (newest CM_FIT_MAX_OBS of
 * obs[0..n), oldest first). Needs two. sd from their spread, bounded to [CM_MIN_SD_PPB, CM_MAX_SD_PPB]. */
bool cm_fit(const cm_obs_t *obs, int n, uint32_t fp, int32_t *err_ppb, int32_t *sd_ppb);

/* Held-out promotion: fit on obs[0..n-1), test on obs[n-1]. If the candidate predicts that interval
 * better than *cur, writes it to *out (CANDIDATE, FITTED; one pass credited if the held-out interval
 * is within its bound) and returns true. */
bool cm_promote(const cm_cal_t *cur, const cm_obs_t *obs, int n, cm_cal_t *out);

/* Shown as approximate? */
bool cm_degraded(bool unc_known, int64_t unc_us);

/*
 * RTC TRIM (1.75 / 1.75-B / 2.06). The PCF85063's crystal runs at its own fixed rate: -23 ppm on a
 * 2.06 and -35 ppm on a 1.75-B (sync history, Dec 2026), against the 25 ppm the firmware assumed.
 * Its offset register adds or removes clock pulses: in MODE 1 one LSB is 4.069 ppm, corrected every
 * 4 minutes, two's complement -64..+63; a positive value slows the clock (NXP PCF85063A, Offset
 * register and calibration example). The rate is measured from network checks: each one compares the
 * time the RTC kept since the last network-sourced RTC write with the network time.
 *
 * Rates here are the RTC's own rate (no trim) in ppb, + = fast. An interval measured with trim code c
 * observed err/span = rate - c x step, so rate = err/span + c x step.
 */
#define CM_RTC_STEP_PPB        4069                /* one offset LSB, MODE 1 */
#define CM_RTC_CODE_MIN        (-64)
#define CM_RTC_CODE_MAX        63
#define CM_RTC_CODE_UNKNOWN    (-128)              /* register not read: interval not usable */
#define CM_RTC_MIN_SPAN_S      (6LL * 3600)        /* shorter intervals: network noise dominates */
#define CM_RTC_MIN_TOTAL_S     (24LL * 3600)
#define CM_RTC_FIT_MAX         10                  /* newest usable intervals */
#define CM_RTC_OUTLIER_PPB     15000               /* from the median: interrupted interval, not drift */
#define CM_RTC_MAX_PPB         200000              /* larger is a fault, not a crystal */
#define CM_RTC_UNTRIMMED_PPB   50000               /* rate bound before a fit */
#define CM_RTC_MIN_BOUND_PPB   5000                /* never claim better than 5 ppm */

typedef struct {
    int64_t span_s;            /* since the RTC was written from the network */
    int64_t err_us;            /* time the RTC kept minus network time: - = slow */
    int8_t code;               /* trim code in effect over the interval, or CM_RTC_CODE_UNKNOWN */
} cm_rtc_obs_t;

/* Span-weighted RTC rate over the newest CM_RTC_FIT_MAX usable intervals of obs[0..n) (oldest
 * first), outliers dropped. Needs two intervals and CM_RTC_MIN_TOTAL_S. *used = intervals kept. */
bool cm_rtc_fit(const cm_rtc_obs_t *obs, int n, int32_t *rate_ppb, int32_t *sd_ppb, int *used);

/* Trim code that cancels rate_ppb (nearest step, clamped). */
int cm_rtc_code(int32_t rate_ppb);

/* Rate bound for the time the RTC keeps with code applied: the residual rate plus 2 sd, at least
 * CM_RTC_MIN_BOUND_PPB; CM_RTC_UNTRIMMED_PPB without a fit. */
int32_t cm_rtc_bound_ppb(bool fitted, int32_t rate_ppb, int32_t sd_ppb, int code);
