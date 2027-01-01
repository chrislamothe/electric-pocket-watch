#include "battery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "axp.h"
#include "battery_model.h"
#include "battlog.h"
#include "board.h"
#include "clock_model.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "evlog.h"
#include "nvs.h"

static const char *TAG = "battery";

#define POLL_US     (10 * 1000000LL)
#define GAP_MAX_US  (300 * 1000000LL)       /* a restart, even with a new firmware, is over by then */
#define CHARGES     5                       /* measurements kept; their median is the size */
#define POINTS_MAX  2048                    /* one per battery record */
#define SETTLE_US   (15 * 60 * 1000000LL)   /* unplugged: the cell's voltage takes this long to come down */

/* ---------------------------------------------------------------- what is known (NVS "battery") */

typedef struct {
    bm_curve_t curve;
    uint32_t first, last;                   /* the run it was learned from: battery records */
    uint32_t on_s;
} learned_t;

typedef struct {
    uint32_t utc;
    int16_t start_mv;
    int16_t mah;                            /* 0: this charge does not say */
    bm_charge_t c;
} charge_t;

static nvs_handle_t s_nvs;
static bool s_nvs_ok;
static uint32_t s_from;                     /* first battery record of the attached battery */
static learned_t s_learned;                 /* last = 0: none */
static charge_t s_ch[CHARGES];              /* the charges that told the size, oldest first */
static int s_ch_n;
static charge_t s_recent;                   /* the last one since the start, told or not: for the log */
static bm_pace_t s_pace;                    /* how fast it charges: the percentage meanwhile */

static void save(const char *key, const void *v, size_t n)
{
    if (s_nvs_ok) {
        nvs_set_blob(s_nvs, key, v, n);
        nvs_commit(s_nvs);
    }
}

static bool load(const char *key, void *v, size_t n)
{
    size_t got = n;
    return s_nvs_ok && nvs_get_blob(s_nvs, key, v, &got) == ESP_OK && got == n;
}

/* Another battery: nothing learned applies to it. */
static void forget(uint32_t from)
{
    static const bm_curve_t board = BOARD_BATTERY_CURVE;
    if (s_learned.last || s_ch_n || s_pace.full_s) {
        ESP_LOGI(TAG, "the battery was changed: size and curve start again");
        evlog_add("bat_new", "", battery_mah(), 0);
    }
    s_from = from;
    memset(&s_learned, 0, sizeof(s_learned));
    memset(s_ch, 0, sizeof(s_ch));
    s_ch_n = 0;
    memset(&s_pace, 0, sizeof(s_pace));
    axp_set_curve(&board);
    save("from", &s_from, sizeof(s_from));
    save("curve", &s_learned, sizeof(s_learned));
    save("charges", s_ch, sizeof(s_ch));
    save("pace", &s_pace, sizeof(s_pace));
}

int battery_mah(void)
{
    int v[CHARGES], n = s_ch_n;
    for (int i = 0; i < n; i++) {
        int k = i;
        for (; k > 0 && v[k - 1] > s_ch[i].mah; k--) {
            v[k] = v[k - 1];
        }
        v[k] = s_ch[i].mah;
    }
    return n ? (v[(n - 1) / 2] + v[n / 2]) / 2 : 0;         /* median */
}

/* ---------------------------------------------------------------- the curve */

static void learn_curve(void)
{
    full_run_t f = {.from = s_from};
    battlog_full_run(&f);
    if (f.from > s_from) {                  /* the log shows a battery change after what is stored */
        forget(f.from);
    }
    if (!f.found || f.last == s_learned.last) {
        return;
    }
    bm_point_t *p = heap_caps_malloc(POINTS_MAX * sizeof(bm_point_t), MALLOC_CAP_SPIRAM);
    if (!p) {
        return;
    }
    learned_t l = {.first = f.first, .last = f.last, .on_s = f.on_s};
    if (bm_curve_from_run(p, battlog_run_points(f.first, f.last, p, POINTS_MAX), &l.curve)) {
        s_learned = l;
        save("curve", &s_learned, sizeof(s_learned));
        ESP_LOGI(TAG, "curve learned from the last full run (%.1f h): %d mV at 80%%, %d at 50%%, %d at 20%%",
                 l.on_s / 3600.0, l.curve.mv[8], l.curve.mv[5], l.curve.mv[2]);
        axp_set_curve(&s_learned.curve);
        evlog_add("bat_crv", "", (int32_t)(l.on_s / 3600), l.curve.mv[5]);
    }
    heap_caps_free(p);
}

/* ---------------------------------------------------------------- the size, from a charge */

#define KEEP_MAGIC 0x42415432u
static RTC_NOINIT_ATTR struct {             /* the charge in progress: survives a restart, not a power loss */
    uint32_t magic;
    int64_t libc_us;
    int16_t start_mv;
    uint8_t phase;
    int8_t gauge0;                          /* the PMIC's percentage when it began */
    int8_t shown;                           /* percentage shown by now, -1 = not known */
    bm_charge_t c;
    uint32_t check;
} s_keep;

static bool s_tracking;                     /* a charge is being followed */
static bool s_usb;
static int64_t s_last_us, s_next_us;
static int s_rest_mv = -1;                  /* last reading on battery */
static bool s_full;                         /* this cable has seen the charger's "done" */
static int s_cap = -1;                      /* unplugged before that: charge left then, an upper limit while ... */
static int64_t s_cap_until;                 /* ... the voltage still reads high */

static int64_t libc_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

static uint32_t keep_check(void)
{
    return cm_hash(&s_keep, offsetof(__typeof__(s_keep), check), 0x42u);
}

static void keep(void)
{
    s_keep.libc_us = libc_us();
    s_keep.magic = s_tracking ? KEEP_MAGIC : 0;
    s_keep.check = keep_check();
}

/* The percentage while it charges: never falls back, and 100 only when the charger says so. */
static void show_progress(void)
{
    int pct = bm_charge_percent(&s_keep.c, &s_pace, s_keep.gauge0, axp_gauge_percent());
    if (pct > s_keep.shown) {
        s_keep.shown = (int8_t)pct;
    }
    axp_set_charge_percent(s_keep.shown);
}

/* A charge begins; start_mv: at rest before it, or -1. */
static void start(int start_mv)
{
    memset(&s_keep, 0, sizeof(s_keep));
    axp_charger_t c;
    s_keep.phase = axp_charger(&c) ? c.phase : AXP_PH_STOPPED;
    s_keep.start_mv = (int16_t)start_mv;
    int pct = start_mv > 0 ? axp_mv_to_percent(start_mv) : -1;
    s_keep.c.start_pct = (int16_t)(s_cap >= 0 && pct > s_cap ? s_cap : pct);    /* plugged in again at once */
    s_keep.gauge0 = (int8_t)axp_gauge_percent();
    s_keep.shown = -1;
    s_keep.c.icc_ma = (int16_t)axp_charge_current_ma();
    s_keep.c.iterm_ma = (int16_t)axp_termination_ma();
    s_tracking = true;
    s_last_us = esp_timer_get_time();
    s_next_us = s_last_us + POLL_US;
    s_full = false;
    show_progress();
    keep();
    ESP_LOGI(TAG, "charge from %d%% (%d mV), %d mA down to %d mA", s_keep.c.start_pct, start_mv, s_keep.c.icc_ma,
             s_keep.c.iterm_ma);
}

static void count(axp_phase_t phase, int64_t us, bool held)
{
    static int64_t rest;                    /* less than a second: carried on */
    us += rest;
    uint32_t s = (uint32_t)(us / 1000000);
    rest = us % 1000000;
    if (phase == AXP_PH_CC) {
        s_keep.c.cc_s += s;
    } else if (phase == AXP_PH_CV) {
        s_keep.c.cv_s += s;
    } else if (phase <= AXP_PH_PRE) {       /* below 3 V: hardly any charge, at a current it does not tell */
        s_keep.c.held_s += s;
        return;
    } else {
        return;
    }
    s_keep.c.held_s += held ? s : 0;
}

static void finish(void)
{
    s_tracking = false;
    s_full = true;
    keep();
    charge_t c = {.utc = (uint32_t)(libc_us() / 1000000), .start_mv = s_keep.start_mv, .c = s_keep.c,
                  .mah = (int16_t)bm_capacity(&s_keep.c)};
    s_recent = c;
    ESP_LOGI(TAG, "charged from %d%%: %lu min at %d mA, %lu min down to %d mA%s: %d mAh", c.c.start_pct,
             (unsigned long)(c.c.cc_s / 60), c.c.icc_ma, (unsigned long)(c.c.cv_s / 60), c.c.iterm_ma,
             c.c.held_s ? ", held back at times" : "", c.mah);
    if (c.mah) {
        if (s_ch_n == CHARGES) {
            memmove(&s_ch[0], &s_ch[1], sizeof(s_ch[0]) * (CHARGES - 1));
            s_ch_n--;
        }
        s_ch[s_ch_n++] = c;
        save("charges", s_ch, sizeof(s_ch));
        evlog_add("bat_mah", "", c.mah, c.c.start_pct);
    }
    if (bm_pace_add(&s_pace, &c.c)) {
        ESP_LOGI(TAG, "charges from empty to full in %lu min at the set current, tail %lu min",
                 (unsigned long)(s_pace.full_s / 60), (unsigned long)(s_pace.tail_s / 60));
        save("pace", &s_pace, sizeof(s_pace));
    }
    learn_curve();                          /* the run before this charge may have been a full one */
}

void battery_poll(bool usb)
{
    static int gone;
    if (!usb) {
        int64_t now = esp_timer_get_time();
        if (s_usb) {
            s_usb = false;
            s_cap = s_tracking ? s_keep.shown : -1;
            s_cap_until = now + SETTLE_US;
            axp_set_rest_limit(s_cap);
            axp_set_charge_percent(-1);
            if (s_tracking) {
                s_tracking = false;         /* unplugged before "done": says nothing about the size */
                keep();
            }
        } else if (s_cap >= 0 && now >= s_cap_until) {
            s_cap = -1;
            axp_set_rest_limit(-1);
        }
        s_rest_mv = axp_rest_mv();
        return;
    }
    if (!s_usb) {
        s_usb = true;
        gone = 0;
        start(s_rest_mv);
        return;
    }
    int64_t now = esp_timer_get_time();
    if (now < s_next_us) {
        return;
    }
    s_next_us = now + POLL_US;
    axp_charger_t c;
    if (!axp_charger(&c)) {
        return;
    }
    if (!c.battery) {                       /* taken out with the cable in */
        if (++gone == 3) {
            s_tracking = s_full = false;
            axp_set_charge_percent(-1);
            keep();
            forget(battlog_seq());
        }
        return;
    }
    gone = 0;
    if (!s_tracking) {
        axp_set_charge_percent(s_full || c.phase == AXP_PH_DONE ? 100 : -1);     /* topped up now and then: full */
        return;
    }
    count((axp_phase_t)s_keep.phase, now - s_last_us, c.held);
    s_last_us = now;
    bool done = (c.phase == AXP_PH_DONE && (s_keep.phase == AXP_PH_CV || s_keep.phase == AXP_PH_CC)) ||
                (c.phase == AXP_PH_STOPPED && c.idle && s_keep.phase == AXP_PH_CV);
    s_keep.phase = (uint8_t)c.phase;
    if (done) {
        finish();
        axp_set_charge_percent(100);
    } else {
        if (c.phase == AXP_PH_DONE) {       /* was full when it was plugged in */
            axp_set_charge_percent(100);
        } else {
            show_progress();
        }
        keep();
    }
}

/* ---------------------------------------------------------------- start-up */

/* On USB at boot: the charge goes on after a restart, or it began when the cable switched the watch on. */
static void resume(void)
{
    s_usb = true;
    int64_t gap = libc_us() - s_keep.libc_us;
    if (s_keep.magic == KEEP_MAGIC && s_keep.check == keep_check() && gap >= 0 && gap < GAP_MAX_US) {
        s_tracking = true;
        s_last_us = esp_timer_get_time() - gap;
        s_next_us = 0;
        axp_set_charge_percent(s_keep.shown);
        ESP_LOGI(TAG, "charge goes on after the restart (%.0f s)", gap / 1e6);
        return;
    }
    rec_t r;
    int mv = -1;
    if (esp_reset_reason() == ESP_RST_POWERON && battlog_before_boot(&r) && !(r.flags & FLAG_USB) && r.mv &&
        r.why != WHY_BOOT && s_from <= r.seq) {
        mv = r.mv + (r.why == WHY_SLEEP || r.why == WHY_EMPTY ? 0 : AXP_SCREEN_SAG_MV);
    }
    start(mv);
    if (esp_reset_reason() == ESP_RST_POWERON) {
        s_last_us = 0;                      /* since the cable switched the watch on */
    }
}

void battery_init(void)
{
    s_nvs_ok = nvs_open("battery", NVS_READWRITE, &s_nvs) == ESP_OK;
    load("from", &s_from, sizeof(s_from));
    if (load("curve", &s_learned, sizeof(s_learned)) && s_learned.last && bm_curve_ok(&s_learned.curve)) {
        axp_set_curve(&s_learned.curve);
    } else {
        memset(&s_learned, 0, sizeof(s_learned));
    }
    load("pace", &s_pace, sizeof(s_pace));
    if (load("charges", s_ch, sizeof(s_ch))) {
        while (s_ch_n < CHARGES && s_ch[s_ch_n].c.icc_ma) {
            s_ch_n++;
        }
    }
    if (s_from > battlog_seq()) {
        forget(0);                          /* the battery log was erased: it counts from 0 again */
    }
    learn_curve();
    if (axp_vbus_good()) {
        resume();
    }
}

/* ---------------------------------------------------------------- shown and logged */

static int tens(int v) { return (v + 5) / 10 * 10; }

size_t battery_summary(char *buf, size_t len)
{
    int mah = battery_mah(), n;
    if (!mah) {
        n = snprintf(buf, len, "Battery size not known yet: charge it fully once from below %d%%\n", BM_START_MAX_PCT);
    } else if (axp_vbus_good()) {
        n = snprintf(buf, len, "Battery holds about %d mAh\n", tens(mah));
    } else {
        n = snprintf(buf, len, "About %d of %d mAh left\n", tens(mah * axp_rest_percent() / 100), tens(mah));
    }
    return n > 0 ? (size_t)n : 0;
}

static void dump_charge(const char *what, uint32_t utc, int start_mv, const bm_charge_t *c, int mah)
{
    printf("BATTCAP,%s,%lu,%d,%d,%d,%d,%lu,%lu,%lu,%d\n", what, (unsigned long)utc, start_mv, c->start_pct, c->icc_ma,
           c->iterm_ma, (unsigned long)c->cc_s, (unsigned long)c->cv_s, (unsigned long)c->held_s, mah);
}

void battery_dump(void)
{
    static const bm_curve_t board = BOARD_BATTERY_CURVE;
    const bm_curve_t *c = s_learned.last ? &s_learned.curve : &board;
    printf("BATTCURVE,%s,run_h=%.1f,records=%lu-%lu,since=%lu,mv", s_learned.last ? "learned" : "board",
           s_learned.on_s / 3600.0, (unsigned long)s_learned.first, (unsigned long)s_learned.last,
           (unsigned long)s_from);
    for (int i = 0; i < BM_POINTS; i++) {
        printf(",%d", c->mv[i]);
    }
    printf("\nBATTPACE,full_s=%lu,tail_s=%lu,shown=%d\n", (unsigned long)s_pace.full_s, (unsigned long)s_pace.tail_s,
           s_tracking ? s_keep.shown : -1);
    printf("BATTCAP,what,utc,start_mv,start_pct,icc_ma,iterm_ma,cc_s,cv_s,held_s,mah\n");
    for (int i = 0; i < s_ch_n; i++) {
        dump_charge("charge", s_ch[i].utc, s_ch[i].start_mv, &s_ch[i].c, s_ch[i].mah);
    }
    if (s_recent.utc && !s_recent.mah) {
        dump_charge("no_size", s_recent.utc, s_recent.start_mv, &s_recent.c, 0);
    }
    if (s_tracking) {
        dump_charge("now", (uint32_t)(libc_us() / 1000000), s_keep.start_mv, &s_keep.c, 0);
    }
    printf("BATTCAP,end,mah=%d\n", battery_mah());
}
