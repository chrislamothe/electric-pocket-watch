#include "clock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "esp_attr.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "axp.h"
#include "board.h"
#include "clock_model.h"
#include "clock_rtc.h"
#include "evlog.h"
#include "net.h"
#include "settings.h"

static const char *TAG = "clock";

#define MIN_UTC_S           1704067200LL            /* 2024-01-01 */
#define SEC_US              1000000LL
#define HOUR_US             (3600LL * SEC_US)
#define SLEEP_CAP_US        (30LL * SEC_US)         /* 1.75C: the regime the calibration covers */
#define MANUAL_UNC_US       SEC_US                  /* a person pressing at :00 */
#define MANUAL_GUESS_UNC_US (12LL * HOUR_US)        /* started from the build date */
#define MANUAL_SESSION_US   (10LL * 60 * SEC_US)    /* the buttons still correct the setting just made */
#define RETAIN_MAX_US       (10LL * 60 * SEC_US)    /* reset gap accepted for retained time */
#define AUTO_SYNC_US        (24 * HOUR_US)
#define AUTO_SYNC_NO_RTC_US (6 * HOUR_US)           /* 1.75C: its sleep clock follows the temperature, 2-4 s a day */
#define AUTO_RETRY_US       ((s_rtc ? 6 : 2) * HOUR_US)     /* after a failed sync; the RTC can wait longer */
#define RTC_WRITE_DELAY_US  (3LL * SEC_US)          /* manual changes: write once they settle */
#define HIST_N              32

/* Sleep-clock default per board (board.h BOARD_SLEEP_CAL_PPB): 1.75C lab runs 1-5 -7445..-7570 ppm
 * (spread 60 ppm); 1.75 about -5300 ppm, 2.06 about -6700 ppm. A candidate until references on this
 * firmware agree. On the RTC boards it only bridges the time between screen wakes (each wake
 * re-reads the RTC); with the 1.75C value a 1.75 gained ~8 s an hour in between (0.16.7 logs). */
#define CAL_DEFAULT_PPB     BOARD_SLEEP_CAL_PPB
#define CAL_DEFAULT_SD_PPB  BOARD_SLEEP_CAL_SD_PPB

/* ---------------------------------------------------------------- published state (s_mux) */

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    int64_t utc, mono, unc;
    bool known;
    clock_quality_t q;
    clock_source_t src;
} s_a;
static volatile uint32_t s_gen;
static const tz_zone_t *volatile s_zone;        /* NVS "tz"; an entry of the list in tz.c */
static int64_t s_int_sleep_us;                  /* asleep since the last reference */
static int64_t s_rem;                           /* correction remainder carry */
static cm_cal_t s_cal;                          /* written by the service, read by the sleep path */

static int64_t mono(void) { return esp_timer_get_time(); }

/* ---------------------------------------------------------------- service-private state */

typedef enum { REQ_WAKE, REQ_NET, REQ_SHIFT, REQ_ZERO, REQ_CAL_RESET } req_type_t;
typedef struct {
    req_type_t type;
    int64_t a, b, c;
} req_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_hw;                  /* held only during RTC transactions */
static SemaphoreHandle_t s_wake_done, s_net_done;
static volatile bool s_asleep;
static volatile bool s_net_ok;
static TaskHandle_t s_task;
static uint32_t s_fp;                           /* configuration fingerprint */

static bool s_rtc, s_rtc_trusted;
static pcf_status_t s_rtc_last = PCF_OK, s_rtc_write = PCF_OK;
static bool s_rtc_written;
static int64_t s_rtc_wr_s;                      /* UTC of the last verified RTC write, 0 = unknown */
static int32_t s_rtc_wr_ms;                     /* uncertainty of the time written then, -1 = unknown */
static volatile bool s_rtc_write_pending;       /* set by hand, not yet in the RTC */
static int64_t s_rtc_write_at;
static uint32_t s_rtc_failures, s_conflicts, s_refines;

/* RTC trim (clock_model.h, RTC TRIM). */
static int s_rtc_code;                          /* wanted (NVS "rtc_code") */
static bool s_rtc_code_ok;                      /* register read back with it */
static bool s_rtc_wr_net = true;                /* last verified write was network time (NVS "rtc_wnet") */
static cm_rtc_state_t s_rtc_fit = {.follows = true};    /* what the checks say (cm_rtc_judge) */
static int s_rtc_soon;                          /* checks still wanted early, to see what a new trim did */
static volatile int32_t s_rtc_bound_ppb = CM_RTC_UNTRIMMED_PPB;

/* Power sessions of the RTC (hist_t.rtc_run): a new number whenever it had lost its power or ran with other load
 * capacitors. Checks of different sessions say nothing about the trim; those before s_rtc_from were made with
 * other registers and count only where a newer one agrees. All three in NVS. */
static uint8_t s_rtc_run, s_rtc_from;           /* "rtc_run", "rtc_from" */
static uint8_t s_rtc_wr_run;                    /* session of the last verified write ("rtc_wrun") */
static uint8_t s_rtc_regs[PCF_REGS];            /* as last read, at start-up and after every write (USB log) */
typedef struct {
    int64_t wr_s;                               /* last RTC write before it (UTC) */
    pcf_start_t start;
    uint8_t n;                                  /* how often so far */
} rtc_odd_t;
static rtc_odd_t s_rtc_odd;                     /* the last start with anything to put right ("rtc_odd") */

static struct {
    bool ok, by_hand;
    int64_t utc, mono, unc;
} s_ref;                                        /* last reference */
static int64_t s_mono_net;                      /* last network reference, 0 = none */

static volatile int64_t s_next_auto;
static volatile bool s_auto_running;
static volatile bool s_auto_on;

static nvs_handle_t s_nvs;

/* Reference history (NVS "clock"/"hist"): oldest first. */
typedef struct {
    int64_t utc_s;
    int32_t shown_err_ms;      /* displayed time minus the reference, before applying it */
    uint8_t src;               /* clock_source_t */
    uint8_t q_before;
    uint8_t val;               /* cm_val_t against the record in use */
    uint8_t cal_state;         /* after this reference */
    int32_t cal_ppb;           /* record in use for the interval */
    int16_t mv;
    uint8_t promoted;
    uint8_t rtc_run;           /* power session of the RTC (0.19.6; older records: hist_runs) */
    cm_obs_t obs;              /* sleep_us == 0: no previous reference */
    int32_t rtc_span_s;        /* RTC boards: the error is the RTC's over this span since its last network
                                * write (0 = not an RTC check) */
    int8_t rtc_code;           /* trim code in effect over that span */
    uint8_t fine;              /* both ends of the span measured by ntp.c (0.19), not late by up to 0.65 s */
    int16_t temp_c10;          /* mean temperature of the PMIC while asleep since the last record, 0.1 C (0.20.2);
                                * 0 = none */
} hist_t;

/* 0.17 layout (NVS "hist"), converted once at start-up. */
typedef struct {
    int64_t utc_s;
    int32_t shown_err_ms;
    uint8_t src, q_before, val, cal_state;
    int32_t cal_ppb;
    int16_t mv;
    uint8_t promoted, pad;
    cm_obs_t obs;
} hist_v1_t;
static hist_t s_hist[HIST_N];
static int s_hist_n;
static int32_t s_temp_sum, s_temp_n;            /* readings since the last record (s_mux) */

/* Survives ESP32 resets (not power-off), like the libc clock it is checked against. */
#define KEEP_MAGIC 0x434C4B36u
static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    int64_t utc, unc;
    uint32_t known, src;
    uint32_t check;
} s_keep;

/* ---------------------------------------------------------------- reads (any task, lock-free) */

static int64_t est_at(int64_t m)
{
    taskENTER_CRITICAL(&s_mux);
    int64_t u = s_a.utc + (m - s_a.mono);
    taskEXIT_CRITICAL(&s_mux);
    return u;
}

static int64_t now_est(void) { return est_at(mono()); }

bool clock_utc_us(int64_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    bool set = s_a.q != CLOCK_UNSET;
    int64_t u = s_a.utc + (mono() - s_a.mono);
    taskEXIT_CRITICAL(&s_mux);
    *out = u;
    return set;
}

const tz_zone_t *clock_zone(void)
{
    const tz_zone_t *z = s_zone;
    return z ? z : tz_default();
}

void clock_set_zone(const tz_zone_t *z)
{
    settings_set_str("tz", z->id);
    s_zone = z;
    taskENTER_CRITICAL(&s_mux);
    s_gen++;                                          /* the face draws again */
    taskEXIT_CRITICAL(&s_mux);
    int64_t u;
    clock_utc_us(&u);
    evlog_add("tz", "", tz_offset_min(z, u / SEC_US), 0);
    ESP_LOGI(TAG, "time zone %s", z->id);
}

void clock_local_at(const tz_zone_t *z, int64_t utc_s, struct tm *out)
{
    int off = tz_offset_min(z, utc_s);
    time_t t = (time_t)(utc_s + off * 60);
    gmtime_r(&t, out);
    out->tm_isdst = off != z->std_min;
}

bool clock_local(struct tm *out)
{
    int64_t u;
    if (!clock_utc_us(&u)) {
        memset(out, 0, sizeof(*out));
        out->tm_hour = 10;
        out->tm_min = 10;
        out->tm_mday = 1;
        out->tm_year = 126;
        return false;
    }
    clock_local_at(clock_zone(), u / SEC_US, out);
    return true;
}

clock_quality_t clock_quality(void) { return s_a.q; }
clock_source_t clock_source(void) { return s_a.src; }
uint32_t clock_generation(void) { return s_gen; }

int64_t clock_uncertainty_us(bool *known)
{
    taskENTER_CRITICAL(&s_mux);
    int64_t unc = s_a.unc, at = s_a.mono;
    bool k = s_a.known && s_a.q != CLOCK_UNSET;
    taskEXIT_CRITICAL(&s_mux);
    if (known) {
        *known = k;
    }
    return unc + cm_elapsed_unc_us(mono() - at);
}

bool clock_degraded(void)
{
    if (s_a.q == CLOCK_UNSET) {
        return false;                                 /* the faces say "not set" instead */
    }
    bool known;
    int64_t unc = clock_uncertainty_us(&known);
    return cm_degraded(known, unc);
}

/* ---------------------------------------------------------------- state changes */

static void keep_save(void)
{
    taskENTER_CRITICAL(&s_mux);
    int64_t unc = s_a.unc + cm_elapsed_unc_us(mono() - s_a.mono);
    s_keep.utc = s_a.utc + (mono() - s_a.mono);
    s_keep.unc = unc;
    s_keep.known = s_a.known;
    s_keep.src = s_a.src;
    s_keep.magic = s_a.q != CLOCK_UNSET ? KEEP_MAGIC : 0;
    s_keep.check = cm_hash(&s_keep, offsetof(__typeof__(s_keep), check), 0x4B45u);
    taskEXIT_CRITICAL(&s_mux);
}

/* libc mirror (logs, and the retained check across resets) and the retained record. */
static void mirror(void)
{
    int64_t u = now_est();
    struct timeval tv = {.tv_sec = (time_t)(u / SEC_US), .tv_usec = (suseconds_t)(u % SEC_US)};
    settimeofday(&tv, NULL);
    keep_save();
}

static void publish(int64_t utc, int64_t m, int64_t unc, bool known, clock_quality_t q, clock_source_t src)
{
    taskENTER_CRITICAL(&s_mux);
    s_a.utc = utc;
    s_a.mono = m;
    s_a.unc = unc;
    s_a.known = known;
    s_a.q = q;
    s_a.src = src;
    s_gen++;
    taskEXIT_CRITICAL(&s_mux);
    mirror();
}

/* RTC uncertainty at now_s (the time just read from it): that of the time last written, plus the rate
 * bound (measured, or CM_RTC_UNTRIMMED_PPB) since then. */
static int64_t rtc_unc(int64_t now_s, bool *known)
{
    *known = s_rtc_wr_s > 0 && now_s >= s_rtc_wr_s && s_rtc_wr_ms >= 0;
    return *known ? s_rtc_wr_ms * 1000LL + cm_elapsed_unc_us((now_s - s_rtc_wr_s) * SEC_US) * s_rtc_bound_ppb / CM_AWAKE_PPB : 0;
}

/* ---------------------------------------------------------------- persistence */

/* What a calibration depends on. SLEEP_PATH stands for the code around light sleep: change it when that
 * changes how long the watch is awake per sleep (or anything else that shifts the measured error), and
 * only then: a new value sends every 1.75C back to the default until two syncs confirm it. (Until 0.18
 * the firmware's minor version stood here; the string is unchanged, so 0.18 calibrations stay valid.) */
#define SLEEP_PATH "0.18"

static void fingerprint_init(void)
{
    char s[96];
    snprintf(s, sizeof(s), "%s|%s|%lld|%d.%d.%d|%s", BOARD_SHORT,
#if CONFIG_RTC_CLK_SRC_INT_8MD256
             "RC_FAST/256",
#elif CONFIG_RTC_CLK_SRC_INT_RC
             "RC_SLOW",
#else
             "other",
#endif
             (long long)SLEEP_CAP_US, ESP_IDF_VERSION_MAJOR, ESP_IDF_VERSION_MINOR, ESP_IDF_VERSION_PATCH, SLEEP_PATH);
    s_fp = cm_hash(s, strlen(s), 0);
    ESP_LOGI(TAG, "configuration %s -> %08lx", s, (unsigned long)s_fp);
}

static cm_cal_t cal_default(void)
{
    cm_cal_t c = {.state = CM_CAL_CANDIDATE, .fingerprint = s_fp, .err_ppb = CAL_DEFAULT_PPB,
                  .sd_ppb = CAL_DEFAULT_SD_PPB, .source = CM_CAL_SRC_DEFAULT};
    cm_cal_seal(&c);
    return c;
}

static void cal_set(const cm_cal_t *c, bool save)
{
    taskENTER_CRITICAL(&s_mux);
    s_cal = *c;
    taskEXIT_CRITICAL(&s_mux);
    if (save && s_nvs) {
        nvs_set_blob(s_nvs, "cal", c, sizeof(*c));
        nvs_commit(s_nvs);
    }
}

/* 0.17 history to 0.18: same records plus the RTC span. An old record is an RTC check when the time it
 * replaced came straight from the RTC (no sleep bridge since the last reference) and the record before
 * it was network time, which wrote the RTC; the trim was 0 (never set before 0.18). */
static void hist_migrate(int n)
{
    static hist_v1_t old[HIST_N];
    size_t len = sizeof(old);
    if (nvs_get_blob(s_nvs, "hist", old, &len) != ESP_OK || len != sizeof(old)) {
        return;
    }
    memset(s_hist, 0, sizeof(s_hist));
    for (int i = 0; i < n; i++) {
        hist_t *h = &s_hist[i];
        const hist_v1_t *o = &old[i];
        h->utc_s = o->utc_s;
        h->shown_err_ms = o->shown_err_ms;
        h->src = o->src;
        h->q_before = o->q_before;
        h->val = o->val;
        h->cal_state = o->cal_state;
        h->cal_ppb = o->cal_ppb;
        h->mv = o->mv;
        h->promoted = o->promoted;
        h->obs = o->obs;
        if (i > 0 && o->src == CLOCK_SRC_NETWORK && o->q_before != CLOCK_UNSET && o->obs.sleep_us == 0 &&
            old[i - 1].src == CLOCK_SRC_NETWORK && o->utc_s > old[i - 1].utc_s) {
            h->rtc_span_s = (int32_t)(o->utc_s - old[i - 1].utc_s);
        }
        h->rtc_code = 0;
    }
    s_hist_n = n;
    nvs_set_blob(s_nvs, "hist2", s_hist, sizeof(s_hist));
    nvs_erase_key(s_nvs, "hist");
    nvs_commit(s_nvs);
    ESP_LOGI(TAG, "history: %d records converted to the 0.18 format", n);
}

/* Records from before 0.19.6 have no session number. A reference that found no time at all came after the RTC
 * had lost its power. */
static void hist_runs(void)
{
    for (int i = 0; i < s_hist_n; i++) {
        if (i > 0 && s_hist[i].q_before == CLOCK_UNSET) {
            s_rtc_run++;
        }
        s_hist[i].rtc_run = s_rtc_run;
    }
    s_rtc_wr_run = s_rtc_run;
    if (s_hist_n) {
        nvs_set_blob(s_nvs, "hist2", s_hist, sizeof(s_hist));
    }
    nvs_set_u8(s_nvs, "rtc_wrun", s_rtc_wr_run);
    nvs_set_u8(s_nvs, "rtc_run", s_rtc_run);
    nvs_commit(s_nvs);
}

/* References before 0.19 claimed +-100 ms; SNTP was up to 0.65 s late. Their intervals still count, for as
 * much as they are worth. */
static void hist_old_refs(void)
{
    for (int i = 0; i < s_hist_n; i++) {
        if (s_hist[i].obs.ref_unc_us == 200000) {
            s_hist[i].obs.ref_unc_us = 700000;
        }
    }
}

static void store_init(void)
{
    if (nvs_open("clock", NVS_READWRITE, &s_nvs) != ESP_OK) {
        s_nvs = 0;
        ESP_LOGE(TAG, "NVS unavailable: calibration and history not kept");
    }
    cm_cal_t c;
    size_t len = sizeof(c);
    if (s_nvs && nvs_get_blob(s_nvs, "cal", &c, &len) == ESP_OK && len == sizeof(c) && cm_cal_valid(&c) &&
        c.fingerprint == s_fp && c.source != CM_CAL_SRC_DEFAULT) {   /* a stored default: today's default */
        if (c.sd_ppb < CM_FIT_MIN_SD_PPB) {             /* before 0.20.2 it claimed 25 ppm */
            c.sd_ppb = CM_FIT_MIN_SD_PPB;
            cm_cal_seal(&c);
        }
        cal_set(&c, false);
    } else {
        c = cal_default();
        cal_set(&c, false);
    }
    len = sizeof(s_hist);
    int32_t n = 0;
    if (s_nvs && nvs_get_i32(s_nvs, "hist_n", &n) == ESP_OK && n > 0 && n <= HIST_N) {
        if (nvs_get_blob(s_nvs, "hist2", s_hist, &len) == ESP_OK && len == sizeof(s_hist)) {
            s_hist_n = (int)n;
        } else {
            hist_migrate((int)n);
        }
        hist_old_refs();
    }
    if (s_nvs) {
        nvs_get_i64(s_nvs, "rtc_wr", &s_rtc_wr_s);
        int8_t code = 0;
        uint8_t wnet = 1;
        nvs_get_i8(s_nvs, "rtc_code", &code);
        nvs_get_u8(s_nvs, "rtc_wnet", &wnet);           /* absent: units before 0.18 synced over the network */
        s_rtc_code = code;
        s_rtc_wr_net = wnet != 0;
        s_rtc_wr_ms = s_rtc_wr_net ? 650 : 1000;        /* written before 0.19: SNTP was up to 0.65 s late */
        nvs_get_i32(s_nvs, "rtc_wunc", &s_rtc_wr_ms);
        if (nvs_get_u8(s_nvs, "rtc_run", &s_rtc_run) != ESP_OK) {
            hist_runs();
        }
        nvs_get_u8(s_nvs, "rtc_from", &s_rtc_from);
        nvs_get_u8(s_nvs, "rtc_wrun", &s_rtc_wr_run);
        len = sizeof(s_rtc_odd);
        if (nvs_get_blob(s_nvs, "rtc_odd", &s_rtc_odd, &len) != ESP_OK || len != sizeof(s_rtc_odd)) {
            memset(&s_rtc_odd, 0, sizeof(s_rtc_odd));
        }
    }
}

/* Too short to say anything about the clock's rate. */
static bool hist_short(const hist_t *h)
{
    return s_rtc ? h->rtc_span_s < 3 * 3600 && h->obs.sleep_us + h->obs.awake_us < 3 * HOUR_US
                 : h->obs.sleep_us < CM_MIN_OBS_SLEEP_US;
}

/* Which record makes room for a new one: the oldest that says nothing, else the oldest. Every restart adds a short
 * one, and in Dec 2026 they had pushed all useful checks out of a 2.06. The newest eight stay whatever they are, for
 * the log. */
static int hist_victim(void)
{
    for (int i = 0; i < HIST_N - 8; i++) {
        if (hist_short(&s_hist[i])) {
            return i;
        }
    }
    return 0;
}

static void hist_add(const hist_t *h)
{
    if (s_hist_n == HIST_N) {
        int i = hist_victim();
        memmove(&s_hist[i], &s_hist[i + 1], sizeof(hist_t) * (HIST_N - 1 - i));
        s_hist_n--;
    }
    s_hist[s_hist_n++] = *h;
    if (s_nvs) {
        nvs_set_blob(s_nvs, "hist2", s_hist, sizeof(s_hist));
        nvs_set_i32(s_nvs, "hist_n", s_hist_n);
        nvs_commit(s_nvs);
    }
}

/* ---------------------------------------------------------------- hardware ownership */

/* Service only. Waits while the controller is between its sleep check and the wake. */
static void hw_begin(void)
{
    for (;;) {
        xSemaphoreTake(s_hw, portMAX_DELAY);
        if (!s_asleep) {
            return;
        }
        xSemaphoreGive(s_hw);
        vTaskDelay(1);
    }
}

static void hw_end(void) { xSemaphoreGive(s_hw); }

/* ---------------------------------------------------------------- references (service task) */

static void rtc_failed(pcf_status_t st, const char *during)
{
    s_rtc_last = st;
    s_rtc_failures++;
    if (st == PCF_OSC_LOST || st == PCF_STOPPED || st == PCF_BAD_DATA || st == PCF_NO_TICK) {
        s_rtc_trusted = false;                                    /* until a verified write */
    }
    evlog_add("rtc_err", during, st, 0);
    ESP_LOGW(TAG, "RTC %s: %s%s", during, pcf_status_text(st), s_rtc_trusted ? "" : " - not trusted until a sync");
}

/* ---------------------------------------------------------------- RTC trim (service task / start-up) */

#define RTC_ROUGH_MIN_S 86400       /* spans between SNTP references (before 0.19) need this length to be of use */

/* Rate and bound from the RTC checks in the history. */
static void rtc_fit_refresh(void)
{
    static cm_rtc_obs_t o[HIST_N];
    int n = 0, since = 0;
    for (int i = 0; i < s_hist_n; i++) {
        if (s_hist[i].rtc_span_s > 0 && (s_hist[i].fine || s_hist[i].rtc_span_s >= RTC_ROUGH_MIN_S)) {
            o[n].span_s = s_hist[i].rtc_span_s;
            o[n].err_us = (int64_t)s_hist[i].shown_err_ms * 1000;
            o[n].code = s_hist[i].rtc_code;
            o[n].run = s_hist[i].rtc_run;
            n++;
            if ((uint8_t)(s_rtc_run - s_hist[i].rtc_run) > (uint8_t)(s_rtc_run - s_rtc_from)) {
                since = n;
            }
        }
    }
    s_rtc_fit = cm_rtc_judge(o, n, since);
    int32_t b = cm_rtc_state_bound_ppb(&s_rtc_fit, s_rtc_code);
    if (!s_rtc_code_ok) {                                   /* the chip may hold another code (0 after power loss) */
        int32_t b0 = cm_rtc_state_bound_ppb(&s_rtc_fit, 0);
        b = b > b0 ? b : b0;
        b = b > CM_RTC_UNTRIMMED_PPB ? b : CM_RTC_UNTRIMMED_PPB;
    }
    s_rtc_bound_ppb = b;
}

/* Puts the wanted code in the offset register (it returns to 0 when the chip loses power). */
static void rtc_trim_ensure(void)
{
    int code = 0;
    bool m1 = false;
    s_rtc_code_ok = pcf_offset_get(&code, &m1) && code == s_rtc_code && (m1 || code == 0);
    if (!s_rtc_code_ok) {
        pcf_status_t st = pcf_offset_set(s_rtc_code);
        s_rtc_code_ok = st == PCF_OK;
        if (st != PCF_OK) {
            evlog_add("rtc_err", "trim", st, s_rtc_code);
            ESP_LOGW(TAG, "RTC trim %+d: %s", s_rtc_code, pcf_status_text(st));
        } else {
            ESP_LOGI(TAG, "RTC trim %+d (%+.1f ppm) set", s_rtc_code, s_rtc_code * CM_RTC_STEP_PPB / -1000.0);
        }
    }
    pcf_regs(s_rtc_regs);
}

static void rtc_code_save(void)
{
    if (s_nvs) {
        nvs_set_i8(s_nvs, "rtc_code", (int8_t)s_rtc_code);
        nvs_commit(s_nvs);
    }
}

/* The interval that is open now had more than one trim or rate: no check when it closes. */
static void rtc_iv_drop(void)
{
    s_rtc_wr_net = false;
    if (s_nvs) {
        nvs_set_u8(s_nvs, "rtc_wnet", 0);
        nvs_commit(s_nvs);
    }
}

/* What the RTC was found with (clock_rtc.h). A new session after a power loss; the trim stays, it is still the same
 * crystal. After other load capacitors its rate is another one from here on: trim 0 until it is measured. */
static void rtc_started(const pcf_start_t *st)
{
    if (!st->reset && !st->fixed) {
        return;
    }
    evlog_add("rtc_regs", st->reset ? "reset" : st->rate ? "cap_sel" : "set",
              st->found[0] << 16 | st->found[1] << 8 | st->found[2], st->found[4]);
    s_rtc_odd.wr_s = s_rtc_wr_s;
    s_rtc_odd.start = *st;
    s_rtc_odd.n += s_rtc_odd.n < 255;
    if (st->reset || st->rate) {
        s_rtc_run++;
    }
    if (st->rate) {
        s_rtc_from = s_rtc_run;
    }
    if (s_nvs) {
        nvs_set_blob(s_nvs, "rtc_odd", &s_rtc_odd, sizeof(s_rtc_odd));
        nvs_set_u8(s_nvs, "rtc_run", s_rtc_run);
        nvs_set_u8(s_nvs, "rtc_from", s_rtc_from);
        nvs_commit(s_nvs);
    }
    if (st->rate && s_rtc_code) {
        s_rtc_code = 0;
        rtc_code_save();
        rtc_iv_drop();
    }
}

/* After a network check: refit, and change the trim when the nearest code changed (0 when the RTC does not
 * follow the register). The new code applies from the RTC write that check just made, so every later
 * interval has one code. */
static void rtc_trim_update(void)
{
    rtc_fit_refresh();
    if ((s_rtc_fit.follows && !s_rtc_fit.ok) || !settings_get_int("auto_cal", CLOCK_AUTO_CAL_DEFAULT)) {
        return;
    }
    int want = s_rtc_fit.code;
    if (want == s_rtc_code) {
        return;
    }
    if (s_rtc_fit.follows) {
        ESP_LOGI(TAG, "RTC runs %+.1f ppm (sd %.1f, %d checks): trim %+d -> %+d", s_rtc_fit.rate_ppb / 1000.0,
                 s_rtc_fit.sd_ppb / 1000.0, s_rtc_fit.used, s_rtc_code, want);
    } else {
        ESP_LOGW(TAG, "the RTC does not follow its trim register: trim %+d -> 0", s_rtc_code);
    }
    evlog_add("rtctrim", s_rtc_fit.follows ? "" : "off", want, s_rtc_fit.rate_ppb / 1000);
    if (abs(want - s_rtc_code) > 1) {
        s_rtc_soon = 2;
    }
    s_rtc_code = want;
    rtc_code_save();
    rtc_trim_ensure();
    rtc_fit_refresh();
}

static void rtc_write_now(bool from_net)
{
    s_rtc_written = true;
    s_rtc_write = pcf_write(now_est);
    s_rtc_write_pending = false;
    if (s_rtc_write == PCF_OK) {
        s_rtc_trusted = true;
        s_rtc_last = PCF_OK;
        bool known;
        int64_t unc = clock_uncertainty_us(&known);
        s_rtc_wr_s = now_est() / SEC_US;
        s_rtc_wr_ms = known && unc < HOUR_US ? (int32_t)(unc / 1000 + 1) : -1;
        s_rtc_wr_net = from_net;
        s_rtc_wr_run = s_rtc_run;
        if (s_nvs) {
            nvs_set_i64(s_nvs, "rtc_wr", s_rtc_wr_s);
            nvs_set_i32(s_nvs, "rtc_wunc", s_rtc_wr_ms);
            nvs_set_u8(s_nvs, "rtc_wnet", from_net ? 1 : 0);
            nvs_set_u8(s_nvs, "rtc_wrun", s_rtc_wr_run);
            nvs_commit(s_nvs);
        }
        rtc_trim_ensure();
    } else {
        rtc_failed(s_rtc_write, "write");
        s_rtc_trusted = false;
    }
}

/* An RTC check that a network reference closes: span since the RTC's last network write, trim code. */
typedef struct {
    int64_t span_s;
    int code;
} rtc_iv_t;

/* Close the interval since the last reference and anchor to this one. Network and manual
 * references (record) are checked against the calibration and kept in the history. */
static void take_reference(int64_t utc, int64_t m, int64_t unc, clock_source_t src, bool record, const rtc_iv_t *iv)
{
    clock_quality_t q_before = s_a.q;
    clock_source_t src_before = s_a.src;
    int64_t shown = q_before != CLOCK_UNSET ? est_at(m) - utc : 0;
    taskENTER_CRITICAL(&s_mux);
    int64_t slept = s_int_sleep_us;
    s_int_sleep_us = 0;
    taskEXIT_CRITICAL(&s_mux);

    hist_t h = {.utc_s = utc / SEC_US, .shown_err_ms = (int32_t)(shown / 1000), .src = (uint8_t)src,
                .q_before = (uint8_t)q_before, .cal_ppb = s_cal.err_ppb, .rtc_code = CM_RTC_CODE_UNKNOWN,
                .rtc_run = s_rtc_run};
    if (s_ref.ok) {
        int64_t elapsed = m - s_ref.mono;
        h.obs.sleep_us = slept;
        h.obs.awake_us = elapsed - slept;
        h.obs.raw_err_us = elapsed - (utc - s_ref.utc);
        h.obs.ref_unc_us = s_ref.unc + unc;
        h.obs.fingerprint = s_fp;
        if (!s_rtc && !cm_plausible(&h.obs, s_cal.err_ppb)) {
            ESP_LOGW(TAG, "%+.0f s in %.1f h is no clock error (time zone or setting changed): not counted",
                     h.obs.raw_err_us / 1e6, elapsed / 3.6e9);
            memset(&h.obs, 0, sizeof(h.obs));
        }
    }
    /* The time it replaced came straight from the RTC (re-anchored with no sleep since), so the error
     * is the RTC's own over the span. */
    if (iv && iv->span_s > 0 && iv->span_s < INT32_MAX && s_ref.ok && slept == 0 && q_before != CLOCK_UNSET &&
        src_before != CLOCK_SRC_RETAINED && src_before != CLOCK_SRC_MANUAL) {
        h.rtc_span_s = (int32_t)iv->span_s;
        h.rtc_code = (int8_t)iv->code;
        h.rtc_run = s_rtc_wr_run;
        h.fine = s_rtc_wr_ms >= 0 && s_rtc_wr_ms < 500 && unc < 500000 &&
                 (iv->span_s >= 6 * 3600 || s_rtc_wr_ms * 1000LL + unc < iv->span_s * 10);    /* short: 10 ppm */
    }
    s_ref.ok = true;
    s_ref.by_hand = src == CLOCK_SRC_MANUAL;
    s_ref.utc = utc;
    s_ref.mono = m;
    s_ref.unc = unc;
    publish(utc, m, unc, true, CLOCK_READY, src);
    if (!record) {
        return;
    }

    taskENTER_CRITICAL(&s_mux);
    int32_t temp_sum = s_temp_sum, temp_n = s_temp_n;
    s_temp_sum = s_temp_n = 0;
    taskEXIT_CRITICAL(&s_mux);
    h.temp_c10 = (int16_t)(temp_n ? temp_sum / temp_n : 0);

    cm_val_t v = h.obs.sleep_us ? cm_validate(&s_cal, &h.obs) : CM_VAL_SKIP;
    h.val = (uint8_t)v;
    if (!s_rtc && v != CM_VAL_SKIP) {
        cm_cal_t c = s_cal;
        bool changed = cm_cal_note(&c, v);
        if (settings_get_int("auto_cal", CLOCK_AUTO_CAL_DEFAULT)) {
            static cm_obs_t obs[HIST_N + 1];
            int n = 0;
            for (int i = 0; i < s_hist_n; i++) {
                if (s_hist[i].obs.sleep_us) {
                    obs[n++] = s_hist[i].obs;
                }
            }
            obs[n++] = h.obs;
            cm_cal_t p;
            if (cm_promote(&c, obs, n, &p)) {
                ESP_LOGI(TAG, "calibration: fitted %+.1f ppm (sd %.1f) predicts the newest interval better than "
                         "%+.1f ppm: now in use", p.err_ppb / 1000.0, p.sd_ppb / 1000.0, c.err_ppb / 1000.0);
                evlog_add("cal_new", "", p.err_ppb / 1000, c.err_ppb / 1000);
                c = p;
                changed = true;
                h.promoted = 1;
            }
        }
        if (changed) {
            cm_cal_seal(&c);
            cal_set(&c, true);
        }
    }
    h.cal_state = (uint8_t)s_cal.state;
    h.mv = (int16_t)axp_battery_mv();
    hist_add(&h);
    evlog_add(src == CLOCK_SRC_NETWORK ? "net_ref" : "man_ref", v == CM_VAL_PASS ? "pass" : v == CM_VAL_FAIL ? "FAIL" : "-",
              h.shown_err_ms, (int32_t)(h.obs.sleep_us / SEC_US));
    if (q_before != CLOCK_UNSET && h.rtc_span_s) {
        ESP_LOGI(TAG, "%s reference: the clock showed %+.3f s, after %.1f h on the RTC with trim %+d",
                 src == CLOCK_SRC_NETWORK ? "network" : "manual", shown / 1e6, h.rtc_span_s / 3600.0, h.rtc_code);
    } else if (q_before != CLOCK_UNSET) {
        ESP_LOGI(TAG, "%s reference: the clock showed %+.3f s (%.1f h since the last reference, %.1f h asleep)%s",
                 src == CLOCK_SRC_NETWORK ? "network" : "manual", shown / 1e6,
                 (h.obs.sleep_us + h.obs.awake_us) / 3.6e9,
                 h.obs.sleep_us / 3.6e9, v == CM_VAL_PASS ? ", within the calibration" : v == CM_VAL_FAIL ? ", OUTSIDE the calibration" : "");
    }
}

/* RTC boards, before the first frame of a display wake: whole-second read. */
static void rtc_wake_coarse(void)
{
    int64_t r = 0;
    pcf_status_t st = pcf_read(&r);
    if (st != PCF_OK) {
        rtc_failed(st, "wake");
        return;
    }
    bool known;
    int64_t unc = rtc_unc(r, &known);
    int64_t m = mono(), est = est_at(m), lo = r * SEC_US;
    if (est >= lo - 20000 && est < lo + 1020000) {
        /* The corrected bridge agrees with the RTC second: keep its fraction. */
        taskENTER_CRITICAL(&s_mux);
        int64_t cur = s_a.unc + cm_elapsed_unc_us(m - s_a.mono);
        s_a.unc = cur < SEC_US + unc ? cur : SEC_US + unc;
        s_a.mono = m;
        s_a.utc = est;
        s_a.known = known;
        s_a.q = CLOCK_READY;
        s_gen++;
        taskEXIT_CRITICAL(&s_mux);
    } else {
        publish(lo + 500000, m, 500000 + unc, known, CLOCK_READY, CLOCK_SRC_RTC);
        evlog_add("rtc_fix", "coarse", (int32_t)((est - lo - 500000) / 1000), 0);
        ESP_LOGI(TAG, "wake: estimate was %+lld ms off the RTC second", (long long)((est - lo - 500000) / 1000));
    }
}

/* Then the RTC's seconds rollover (+-1 ms): up to 1.3 s. */
static void rtc_refine(void)
{
    int64_t r = 0, m = 0, win = 0;
    pcf_status_t st = pcf_read_edge(&r, &m, &win);
    if (st != PCF_OK) {
        rtc_failed(st, "refine");
        return;
    }
    s_rtc_last = PCF_OK;
    s_refines++;
    bool known;
    int64_t unc = rtc_unc(r, &known) + win / 2 + 1;
    int64_t utc = r * SEC_US, shift = utc - est_at(m);
    clock_source_t src = (s_a.src == CLOCK_SRC_NETWORK || s_a.src == CLOCK_SRC_MANUAL) && llabs(shift) < 2 * SEC_US
                             ? s_a.src : CLOCK_SRC_RTC;
    take_reference(utc, m, unc, src, false, NULL);
    taskENTER_CRITICAL(&s_mux);
    s_a.known = known;
    taskEXIT_CRITICAL(&s_mux);
    if (llabs(shift) >= 5000) {
        evlog_add("rtc_fix", "edge", (int32_t)(shift / 1000), (int32_t)win);
        ESP_LOGI(TAG, "re-anchored on the RTC: %+lld ms (rollover bracket %lld us)", (long long)(shift / 1000),
                 (long long)win);
    }
}

/* Daily with a clock chip, every 6 h without; sooner while the watch is still learning its own rate: after 1, 2, 4
 * hours on the 1.75C, after 6.5 h (long enough for a trim check, CM_RTC_MIN_SPAN_S) on RTC boards, there also twice
 * after a new trim and after a check that does not fit the others (lost time, or a real change?). last_us: the
 * interval that this sync closed. */
static int64_t next_sync_in(int64_t last_us)
{
    if (s_rtc) {
        return s_rtc_fit.ok && s_rtc_fit.newest_ok && !s_rtc_soon ? AUTO_SYNC_US : 13 * HOUR_US / 2;
    }
    if (s_cal.state == CM_CAL_QUALIFIED) {
        return AUTO_SYNC_NO_RTC_US;
    }
    int64_t t = 2 * last_us;
    return t < HOUR_US ? HOUR_US : t > AUTO_SYNC_NO_RTC_US ? AUTO_SYNC_NO_RTC_US : t;
}

void clock_note_temp(int16_t c10)
{
    if (c10 == INT16_MIN) {
        return;
    }
    taskENTER_CRITICAL(&s_mux);
    s_temp_sum += c10;
    s_temp_n++;
    taskEXIT_CRITICAL(&s_mux);
}

int clock_auto_sync_hours(void)
{
    return (int)((s_rtc ? AUTO_SYNC_US : AUTO_SYNC_NO_RTC_US) / HOUR_US);
}

static bool apply_network(int64_t utc, int64_t m, int64_t unc)
{
    if (utc / SEC_US < MIN_UTC_S) {
        ESP_LOGW(TAG, "network time %lld rejected", (long long)(utc / SEC_US));
        return false;
    }
    if (s_rtc && s_rtc_trusted) {
        int64_t r = 0;
        if (pcf_read(&r) == PCF_OK) {
            int64_t rtc_off = r * SEC_US + 500000 - (utc + (mono() - m));
            if (llabs(rtc_off) > 2 * SEC_US) {
                s_conflicts++;
                evlog_add("rtcconf", "", (int32_t)(rtc_off / 1000), 0);
                ESP_LOGW(TAG, "RTC was %+lld s off the network time", (long long)(rtc_off / SEC_US));
            }
        }
    }
    rtc_iv_t iv = {0, CM_RTC_CODE_UNKNOWN};
    if (s_rtc && s_rtc_trusted && s_rtc_wr_net && s_rtc_wr_s > 0 && utc / SEC_US > s_rtc_wr_s) {
        int code = 0;
        bool m1 = false;
        if (pcf_offset_get(&code, &m1) && (m1 || code == 0)) {
            iv.code = code;
            iv.span_s = utc / SEC_US - s_rtc_wr_s;
        }
    }
    int64_t last = s_ref.ok ? m - s_ref.mono : 0;
    take_reference(utc, m, unc, CLOCK_SRC_NETWORK, true, &iv);
    s_mono_net = m;
    if (s_rtc) {
        if (s_rtc_soon && iv.span_s >= CM_RTC_MIN_SPAN_S) {
            s_rtc_soon--;
        }
        rtc_write_now(true);
        if (s_rtc_write == PCF_OK) {
            rtc_trim_update();
        }
    }
    s_next_auto = mono() + next_sync_in(last);
    return true;
}

/* Build date at local noon: only a starting point for manual setting, never shown as set time. */
static int64_t build_noon_utc(void)
{
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char m[4] = {0};
    int d = 1, y = 2026;
    sscanf(__DATE__, "%3s %d %d", m, &d, &y);
    const char *p = strstr(mon, m);
    int64_t noon = tz_days(y, p ? (int)(p - mon) / 3 + 1 : 1, d) * 86400 + 12 * 3600;
    return (noon - tz_offset_min(clock_zone(), noon) * 60) * SEC_US;
}

static void manual_shift(int64_t delta)
{
    if (s_a.q == CLOCK_UNSET) {
        publish(build_noon_utc() + delta, mono(), MANUAL_GUESS_UNC_US, false, CLOCK_ESTIMATED, CLOCK_SRC_MANUAL);
        s_ref.ok = false;                                         /* no interval to judge from a guess */
    } else {
        taskENTER_CRITICAL(&s_mux);
        s_a.utc += delta;
        s_a.src = CLOCK_SRC_MANUAL;
        s_gen++;
        taskEXIT_CRITICAL(&s_mux);
        /* Hours and days: another time zone or a wrong setting, so a reference made by hand moves along.
         * Minutes: part of the same setting if it was just made, else the drift that the next :00 press
         * should measure (moving the reference too hid it: a watch without Wi-Fi never learned an error of
         * more than half a minute between settings). A network reference was right: it stays. */
        if (s_ref.by_hand && (llabs(delta) >= HOUR_US || mono() - s_ref.mono < MANUAL_SESSION_US)) {
            s_ref.utc += delta;
        }
        mirror();
    }
    evlog_add("m_shift", "", (int32_t)(delta / SEC_US), 0);
    if (s_rtc) {
        s_rtc_write_pending = true;
        s_rtc_write_at = mono() + RTC_WRITE_DELAY_US;
    }
}

static void manual_zero(int64_t m)
{
    if (s_a.q == CLOCK_UNSET) {
        return;
    }
    /* The person confirms the time with this press. After a time started from a guess there is no
     * open interval (s_ref.ok false), so nothing is judged against the calibration. */
    const int64_t minute = 60 * SEC_US;
    int64_t est = est_at(m);
    int64_t utc = (est + minute / 2) / minute * minute;           /* nearest :00 */
    take_reference(utc, m, MANUAL_UNC_US, CLOCK_SRC_MANUAL, true, NULL);
    if (s_rtc) {
        s_rtc_write_pending = true;
        s_rtc_write_at = mono() + RTC_WRITE_DELAY_US;
    }
}

static void clock_task(void *arg)
{
    (void)arg;
    for (;;) {
        TickType_t wait = pdMS_TO_TICKS(60000);
        if (s_rtc_write_pending) {
            int64_t left = s_rtc_write_at - mono();
            wait = left > 0 ? pdMS_TO_TICKS(left / 1000 + 1) : 0;
        }
        req_t r;
        if (xQueueReceive(s_q, &r, wait) == pdTRUE) {
            switch (r.type) {
            case REQ_WAKE:
                /* While a time set by hand waits to be written, the RTC still holds the old one. */
                if (s_rtc && s_rtc_trusted && !s_rtc_write_pending) {
                    hw_begin();
                    rtc_wake_coarse();
                    hw_end();
                }
                xSemaphoreGive(s_wake_done);
                if (s_rtc && s_rtc_trusted && !s_rtc_write_pending) {
                    hw_begin();
                    rtc_refine();
                    hw_end();
                }
                break;
            case REQ_NET:
                hw_begin();
                s_net_ok = apply_network(r.a, r.b, r.c);
                hw_end();
                xSemaphoreGive(s_net_done);
                break;
            case REQ_SHIFT:
                manual_shift(r.a);
                break;
            case REQ_ZERO:
                manual_zero(r.a);
                break;
            case REQ_CAL_RESET: {
                cm_cal_t c = cal_default();
                cal_set(&c, true);
                evlog_add("cal_rst", "", c.err_ppb / 1000, 0);
                if (s_rtc) {
                    s_rtc_code = 0;
                    rtc_code_save();
                    hw_begin();
                    rtc_trim_ensure();
                    hw_end();
                    rtc_iv_drop();                        /* the open interval had the old code */
                    rtc_fit_refresh();
                }
                break;
            }
            }
        }
        if (s_rtc_write_pending && mono() >= s_rtc_write_at) {
            hw_begin();
            rtc_write_now(false);
            hw_end();
        }
    }
}

/* ---------------------------------------------------------------- start-up */

void clock_init(i2c_master_bus_handle_t bus)
{
    s_hw = xSemaphoreCreateMutex();
    s_q = xQueueCreate(8, sizeof(req_t));
    s_wake_done = xSemaphoreCreateBinary();
    s_net_done = xSemaphoreCreateBinary();
    char zone[40];
    s_zone = settings_get_str("tz", zone, sizeof(zone)) ? tz_find(zone) : NULL;
    ESP_LOGI(TAG, "time zone %s%s", clock_zone()->id, s_zone ? "" : " (none picked)");
    fingerprint_init();
    store_init();
    ESP_LOGI(TAG, "sleep-clock calibration %+.1f ppm (sd %.1f ppm, %s, %s), %d references kept",
             s_cal.err_ppb / 1000.0, s_cal.sd_ppb / 1000.0, s_cal.source == CM_CAL_SRC_FITTED ? "fitted" : "default",
             s_cal.state == CM_CAL_QUALIFIED ? "qualified" : "not yet qualified", s_hist_n);
    s_auto_on = settings_get_int("auto_sync", CLOCK_AUTO_SYNC_DEFAULT) != 0;
    static pcf_start_t start;
    s_rtc = pcf_init(bus, &start);
    if (s_rtc) {
        rtc_started(&start);                        /* the service task is not running yet */
        rtc_trim_ensure();
        rtc_fit_refresh();
        ESP_LOGI(TAG, "RTC trim %+d%s; rate bound %.1f ppm%s", s_rtc_code, s_rtc_code_ok ? "" : " NOT SET",
                 s_rtc_bound_ppb / 1000.0, s_rtc_fit.ok ? " (measured)" : " (not measured yet)");
    }

    struct timeval tv;
    gettimeofday(&tv, NULL);
    int64_t libc_utc = (int64_t)tv.tv_sec * SEC_US + tv.tv_usec, m0 = mono();
    bool keep_ok = s_keep.magic == KEEP_MAGIC &&
                   s_keep.check == cm_hash(&s_keep, offsetof(__typeof__(s_keep), check), 0x4B45u);
    int64_t gap = libc_utc - s_keep.utc;

    if (s_rtc) {
        int64_t r = 0, m = 0, win = 0;
        pcf_status_t st = pcf_read_edge(&r, &m, &win);
        s_rtc_last = st;
        if (st == PCF_OK) {
            s_rtc_trusted = true;
            bool known;
            int64_t unc = rtc_unc(r, &known) + win / 2 + 1;
            s_ref.ok = true;
            s_ref.utc = r * SEC_US;
            s_ref.mono = m;
            s_ref.unc = unc;
            publish(r * SEC_US, m, unc, known, CLOCK_READY, CLOCK_SRC_RTC);
            ESP_LOGI(TAG, "time from the RTC (rollover bracket %lld us)%s", (long long)win,
                     known ? "" : "; accuracy unknown until a sync (no record of the last RTC write)");
        } else {
            ESP_LOGW(TAG, "RTC not usable at start-up: %s", pcf_status_text(st));
        }
    }
    if (s_a.q == CLOCK_UNSET && keep_ok && gap >= 0 && gap <= RETAIN_MAX_US && libc_utc / SEC_US >= MIN_UTC_S) {
        /* Mirrored at every wake, so the reset gap is short; the RC clock carried it (1 % bound). */
        int64_t unc = s_keep.unc + gap / 100 + SEC_US;
        publish(libc_utc, m0, unc, s_keep.known != 0, CLOCK_ESTIMATED, CLOCK_SRC_RETAINED);
        ESP_LOGI(TAG, "time kept over the restart (gap %.1f s, +-%.1f s)", gap / 1e6, unc / 1e6);
    }
    if (s_a.q == CLOCK_UNSET) {
        ESP_LOGW(TAG, "no time source: not set until a sync or manual setting");
    }
    s_next_auto = mono() + AUTO_RETRY_US;           /* the boot sync usually moves this on */
    xTaskCreate(clock_task, "clock", 6144, NULL, 4, &s_task);   /* NVS writes + float logging */
}

/* ---------------------------------------------------------------- wake and sleep */

void clock_display_wake(void)
{
    if (!s_task || !s_rtc || !s_rtc_trusted) {
        return;
    }
    xSemaphoreTake(s_wake_done, 0);
    req_t r = {.type = REQ_WAKE};
    if (xQueueSend(s_q, &r, 0) == pdTRUE) {
        xSemaphoreTake(s_wake_done, pdMS_TO_TICKS(300));   /* coarse read: ~1 ms unless busy */
    }
}

static void sleep_done(int64_t d)
{
    taskENTER_CRITICAL(&s_mux);
    s_int_sleep_us += d;
    if (s_a.q != CLOCK_UNSET) {
        s_a.utc += cm_sleep_correction_us(d, s_cal.err_ppb, &s_rem);
        s_a.unc += cm_sleep_unc_us(d, s_cal.sd_ppb);
        if (s_cal.state != CM_CAL_QUALIFIED) {
            s_a.known = false;
        }
        if (s_a.q == CLOCK_READY) {
            s_a.q = CLOCK_ESTIMATED;
        }
        s_gen++;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (s_a.q != CLOCK_UNSET) {
        mirror();
    }
}

void clock_rtc_hold(bool hold)
{
    static bool held;
    if (s_hw && hold && !held) {
        held = xSemaphoreTake(s_hw, pdMS_TO_TICKS(4000)) == pdTRUE;     /* an RTC write takes up to 2.5 s */
    } else if (held && !hold) {
        held = false;
        xSemaphoreGive(s_hw);
    }
}

esp_err_t clock_light_sleep(void)
{
    if (!s_hw || s_rtc_write_pending || xSemaphoreTake(s_hw, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;                /* RTC transaction in progress or due (a few seconds) */
    }
    s_asleep = true;
    xSemaphoreGive(s_hw);
    int64_t m0 = mono();
    esp_err_t r = esp_light_sleep_start();
    int64_t m1 = mono();
    if (r == ESP_OK) {
        sleep_done(m1 - m0);
    }
    s_asleep = false;
    return r;
}

uint64_t clock_us_until_due(void)
{
    int64_t now = mono(), lim = INT64_MAX;
    if (!s_rtc) {
        lim = SLEEP_CAP_US;
    }
    if (s_auto_on && !s_auto_running) {
        int64_t d = s_next_auto - now;
        if (d < lim) {
            lim = d;
        }
    }
    return lim > 0 ? (uint64_t)lim : 0;
}

static void auto_sync_task(void *arg)
{
    (void)arg;
    evlog_add("sync", "auto", 0, 0);
    /* RTC boards: re-anchor on the RTC first (as a screen wake does). Between wakes the clock runs on
     * the sleep-clock bridge; a reference taken against the bridge logged its drift as clock error
     * (0.16.7: "+15.9 s after 2.0 h") and stepped the time. REQ_WAKE runs before the REQ_NET the sync
     * queues: same service queue. */
    clock_display_wake();
    net_result_t r = net_sync_time_ex(false);          /* saved network only */
    ESP_LOGI(TAG, "auto sync: %s", net_result_text(r));
    if (r != NET_OK && r != NET_OK_OPEN) {
        s_next_auto = mono() + AUTO_RETRY_US;
    }
    s_auto_running = false;
    vTaskDelete(NULL);
}

void clock_background(void)
{
    s_auto_on = settings_get_int("auto_sync", CLOCK_AUTO_SYNC_DEFAULT) != 0;
    if (!s_auto_on || s_auto_running || mono() < s_next_auto || net_busy()) {
        return;
    }
    char ssid[33];
    s_next_auto = mono() + AUTO_RETRY_US;            /* until the job reports */
    if (!settings_get_str("ssid", ssid, sizeof(ssid)) || !ssid[0]) {
        return;
    }
    s_auto_running = true;
    if (xTaskCreate(auto_sync_task, "autosync", 8192, NULL, 3, NULL) != pdPASS) {
        s_auto_running = false;
    }
}

/* ---------------------------------------------------------------- manual and calibration */

void clock_manual_shift(int64_t delta_us)
{
    req_t r = {.type = REQ_SHIFT, .a = delta_us};
    if (s_q) {
        xQueueSend(s_q, &r, 0);
    }
}

void clock_manual_zero_seconds(void)
{
    req_t r = {.type = REQ_ZERO, .a = mono()};       /* the press instant */
    if (s_q) {
        xQueueSend(s_q, &r, 0);
    }
}

void clock_cal_reset(void)
{
    req_t r = {.type = REQ_CAL_RESET};
    if (s_q) {
        xQueueSend(s_q, &r, 0);
    }
}

/* ---------------------------------------------------------------- network time */

bool clock_apply_network(int64_t utc_us, int64_t mono_us, int64_t unc_us)
{
    if (!s_task) {
        return false;
    }
    xSemaphoreTake(s_net_done, 0);
    s_net_ok = false;
    req_t r = {.type = REQ_NET, .a = utc_us, .b = mono_us, .c = unc_us};
    if (xQueueSend(s_q, &r, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGW(TAG, "clock busy: network time dropped");
        return false;
    }
    /* Applied and, on RTC boards, written and verified (up to ~2.5 s). */
    if (xSemaphoreTake(s_net_done, pdMS_TO_TICKS(8000)) != pdTRUE) {
        ESP_LOGW(TAG, "network time: no confirmation from the clock service");
        return false;
    }
    return s_net_ok;
}

/* ---------------------------------------------------------------- diagnostics */

static const char *src_text(clock_source_t s)
{
    static const char *t[] = {"none", "kept over restart", "RTC", "network", "set by hand"};
    return (unsigned)s < sizeof(t) / sizeof(t[0]) ? t[s] : "?";
}

#define ADD(...)                                                                       \
    do {                                                                               \
        if (n >= 0 && (size_t)n < len) {                                               \
            n += snprintf(buf + n, len - n, __VA_ARGS__);                              \
        }                                                                              \
    } while (0)

void clock_summary(char *buf, size_t len)
{
    static const char *q[] = {"not set", "estimated", "ok"};
    int n = 0;
    bool known;
    int64_t unc = clock_uncertainty_us(&known);
    ADD("Time: %s (%s)", q[s_a.q], src_text(s_a.src));
    if (s_a.q != CLOCK_UNSET) {
        if (known) {
            ADD(", +-%.1f s", unc / 1e6);
        } else {
            ADD(", accuracy unknown");
        }
    }
    if (s_mono_net) {
        ADD("\nSynced %.1f h ago", (mono() - s_mono_net) / 3.6e9);
    }
    if (s_rtc) {
        ADD("\nRTC: %s%s%s", s_rtc_trusted ? "running" : "not trusted", s_rtc_last != PCF_OK ? " - " : "",
            s_rtc_last != PCF_OK ? pcf_status_text(s_rtc_last) : "");
        if (s_rtc_written && s_rtc_write != PCF_OK) {
            ADD("\nLast RTC write: %s", pcf_status_text(s_rtc_write));
        }
        if (s_rtc_failures || s_conflicts) {
            ADD("\nRTC failures %lu, conflicts %lu", (unsigned long)s_rtc_failures, (unsigned long)s_conflicts);
        }
        if (s_rtc_fit.ok) {
            ADD("\nRTC drift %+.1f ppm (%d checks), trim %+d%s", s_rtc_fit.rate_ppb / 1000.0, s_rtc_fit.used,
                s_rtc_code, !s_rtc_code_ok ? " not set" : s_rtc_fit.follows ? "" : ": the chip does not follow it");
        } else {
            ADD("\nRTC drift not measured yet, trim %+d%s", s_rtc_code, s_rtc_code_ok ? "" : " not set");
        }
    } else {
        ADD("\nSleep clock: %+.0f ppm (%s), %s", s_cal.err_ppb / 1000.0,
            s_cal.source == CM_CAL_SRC_FITTED ? "fitted" : "default",
            s_cal.state == CM_CAL_QUALIFIED ? "confirmed" : s_cal.passes ? "1 check passed" : "not yet confirmed");
    }
    for (int i = s_hist_n - 1; i >= 0; i--) {
        const hist_t *e = &s_hist[i];
        /* RTC boards: the RTC's error since it was last set; 1.75C: the sleep clock's since the last sync */
        bool check = s_rtc ? e->rtc_span_s > 0 : e->q_before != CLOCK_UNSET && e->obs.sleep_us;
        if (check) {
            double h = s_rtc ? e->rtc_span_s / 3600.0 : (e->obs.sleep_us + e->obs.awake_us) / 3.6e9;
            ADD("\nLast check: %+.1f s after %.1f h", e->shown_err_ms / 1000.0, h);
            break;
        }
    }
    ADD("\nAuto sync %s, auto-calibration %s", s_auto_on ? "on" : "off", settings_get_int("auto_cal", CLOCK_AUTO_CAL_DEFAULT) ? "on" : "off");
}

static void regs_print(const uint8_t r[PCF_REGS])
{
    for (int i = 0; i < PCF_REGS; i++) {
        printf("%02X%s", r[i], i == 3 || i == 10 ? " " : "");       /* control, time, alarms and timer */
    }
}

void clock_history_dump(void)
{
    printf("CLOCKCAL,fp=%08lx,state=%u,source=%u,err_ppb=%ld,sd_ppb=%ld,passes=%u,board=%s,rtc=%d\n",
           (unsigned long)s_cal.fingerprint, s_cal.state, s_cal.source, (long)s_cal.err_ppb, (long)s_cal.sd_ppb,
           s_cal.passes, BOARD_SHORT, s_rtc);
    if (s_rtc) {
        printf("RTCTRIM,code=%d,set=%d,fit=%d,rate_ppb=%ld,sd_ppb=%ld,checks=%d,bound_ppb=%ld,last_write_net=%d,"
               "follows=%d,newest_ok=%d\n",
               s_rtc_code, s_rtc_code_ok, s_rtc_fit.ok, (long)s_rtc_fit.rate_ppb, (long)s_rtc_fit.sd_ppb,
               s_rtc_fit.used, (long)s_rtc_bound_ppb, s_rtc_wr_net, s_rtc_fit.follows, s_rtc_fit.newest_ok);
        printf("RTCREG,run=%u,from=%u,write_run=%u,now=", s_rtc_run, s_rtc_from, s_rtc_wr_run);
        regs_print(s_rtc_regs);
        printf("\nRTCREG,odd_starts=%u", s_rtc_odd.n);
        if (s_rtc_odd.n) {
            const pcf_start_t *o = &s_rtc_odd.start;
            printf(",last=%s,after_write=%lld,found=", o->reset ? "reset" : o->rate ? "cap_sel" : "set",
                   (long long)s_rtc_odd.wr_s);
            regs_print(o->found);
        }
        printf("\n");
    }
    printf("CLOCKHIST,utc_s,src,q_before,shown_err_ms,sleep_us,awake_us,raw_err_us,ref_unc_us,fp,val,cal_ppb,"
           "cal_state_after,promoted,mv,rtc_span_s,rtc_code,fine,rtc_run,temp_c\n");
    for (int i = 0; i < s_hist_n; i++) {
        const hist_t *h = &s_hist[i];
        char temp[12] = "";
        if (h->temp_c10) {
            snprintf(temp, sizeof(temp), "%.1f", h->temp_c10 / 10.0);
        }
        printf("CLOCKHIST,%lld,%u,%u,%ld,%lld,%lld,%lld,%lld,%08lx,%u,%ld,%u,%u,%d,%ld,%d,%u,%u,%s\n",
               (long long)h->utc_s, h->src, h->q_before, (long)h->shown_err_ms, (long long)h->obs.sleep_us,
               (long long)h->obs.awake_us, (long long)h->obs.raw_err_us, (long long)h->obs.ref_unc_us,
               (unsigned long)h->obs.fingerprint, h->val, (long)h->cal_ppb, h->cal_state, h->promoted, h->mv, (long)h->rtc_span_s, h->rtc_code, h->fine, h->rtc_run,
               temp);
    }
    printf("CLOCKHIST,end\n");
    fflush(stdout);
}
