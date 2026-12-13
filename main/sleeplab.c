#include "sleeplab.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "bsp/esp-bsp.h"
#include "axp.h"
#include "board.h"
#include "evlog.h"
#include "i2c_dev.h"
#include "lowpower.h"

static const char *TAG = "sleeplab";

#ifdef BOARD_SLEEPLAB_BARE
#define BLOCK_US    (55 * 60 * 1000000LL)   /* light blocks end at the first 15-min wake after this */
#define DEEP_S      (60 * 60)               /* the deep-sleep blocks' timer */
#else                                       /* 1.75 / 1.75-B: 1 h moves 1-2 mV, too little to compare */
#define BLOCK_US    (175 * 60 * 1000000LL)
#define DEEP_S      (3 * 60 * 60)
#endif
#define SETTLE_US   (60 * 1000000LL)        /* after the deep block: 1 min of light sleep, then read */
#define MAX_REC     24
#define LOW_MV      3680                    /* at rest: about 20% on the 2.06; the test pauses below this */

/* 0.16.10: the rail set. 0.16.9 (2.06): lcd-hold, fresh and even ESP32 deep sleep all drained like
 * base, so the excess is outside the ESP32 and the panel's sleep state. */
typedef enum { V_BASE, V_DEEP, V_DCDC, V_BARE } variant_t;
static const char *const VNAME[] = {"base", "deep", "dcdc-off", "bare"};

static const uint8_t SEQ[] = {
#ifdef BOARD_SLEEPLAB_BARE
    V_BASE, V_DCDC, V_BASE, V_BARE, V_BASE, V_DEEP, V_BASE, V_DCDC, V_BASE, V_BARE, V_BASE,
#else
    V_BASE, V_DCDC, V_BASE, V_DEEP, V_BASE, V_DCDC, V_BASE, V_DEEP, V_BASE,
#endif
};
#define NBLOCKS ((int)sizeof(SEQ))
#define SEQ_VER 2                           /* stored with the results: another set's are dropped */

#define F_BOOT      0x01                    /* deep block ended early by BOOT */

typedef struct {
    uint8_t block, variant, usb, flags;
    int16_t mv0, mv1;
    int8_t g0, g1;
    uint16_t minutes;
    uint16_t screen_on_s;
    uint16_t asleep_pm;                  /* per mille of screen-off time asleep (light-sleep blocks) */
    uint32_t t0, t1;                     /* UTC */
} rec_t;

typedef struct {                         /* the block in progress: survives the deep-sleep restart */
    uint32_t t0;
    int16_t mv0;
    int8_t g0;
    uint8_t usb;
} cur_t;

static nvs_handle_t s_nvs;
static bool s_active, s_pending, s_applied, s_quiet, s_deep_end, s_paused;
static int64_t s_settle_at;
static uint8_t s_flags;
static int s_block;
static cur_t s_cur;
static int64_t s_t0_us, s_off0, s_sleep0;   /* s_t0_us: esp_timer at block start */
static rec_t s_rec[MAX_REC];
static int s_nrec;
static char s_status[64];
static esp_sleep_wakeup_cause_t s_cause;

/* Output pins whose level must survive deep sleep: panel and touch reset released (high; low in
 * the bare block, whose rails are off, so they can't back-power the chips), motor and speaker
 * amplifier off (low). */
static const int HOLD_PINS[] = {BSP_LCD_RST, BOARD_PIN_TOUCH_RST, BOARD_PIN_MOTOR, BOARD_PIN_SPEAKER_PA};
#define NHOLD ((int)(sizeof(HOLD_PINS) / sizeof(HOLD_PINS[0])))

bool sleeplab_supported(void)
{
    return strcmp(BOARD_ID, "175") == 0 || strcmp(BOARD_ID, "206") == 0;
}

bool sleeplab_active(void)
{
    return s_active;
}

bool sleeplab_quiet_boot(void)
{
    return s_quiet;
}

const char *sleeplab_status(void)
{
    return s_status;
}

static variant_t cur_variant(void)
{
    return (variant_t)SEQ[s_block];
}

static bool is_deep(variant_t v)
{
    return v == V_DEEP || v == V_BARE;
}

/* ---------------------------------------------------------------- PMIC rails */

/* AXP2101 (XPowersLib / datasheet): 0x80 bits 0-3 = DCDC1-4 on, 0x90 = ALDO1-4, BLDO1-2, CPUSLDO,
 * DLDO1 on, 0x91 bit 0 = DLDO2 on. DCDC2-4 are set to 0.68 / 0.9 / 1.2 V on these boards: nothing
 * on them runs at the 3.3 V of the I2C pull-ups. DCDC1 (3.3 V) is never switched. */
#define R_DCDC      0x80
#define R_LDO0      0x90
#define R_LDO1      0x91
#define DCDC_2_4    0x0E
#define RAILS_MAGIC 0x5AB1E0FFu

static bool s_dcdc_off;
static uint8_t s_dcdc_saved;
/* The bare block's saved enables: kept through deep sleep and software resets (not power-on, which
 * resets the PMIC too). */
static RTC_NOINIT_ATTR uint32_t s_rails_magic;
static RTC_NOINIT_ATTR uint8_t s_rails[3];

static void dcdc_off(void)
{
    uint8_t v;
    if (s_dcdc_off || !axp_reg_get(R_DCDC, &v)) {
        return;
    }
    s_dcdc_saved = v;
    s_dcdc_off = axp_reg_set(R_DCDC, (uint8_t)(v & ~DCDC_2_4));
}

static void dcdc_restore(void)
{
    if (s_dcdc_off) {
        axp_reg_set(R_DCDC, s_dcdc_saved);
        s_dcdc_off = false;
    }
}

/* ---------------------------------------------------------------- variants */

/* Screen just went off (panel in deep standby from its displayed state, touch asleep). */
static void apply(void)
{
    if (cur_variant() == V_DCDC) {
        dcdc_off();
    }
    s_applied = true;
}

/* Back to normal with the screen still off, at the end of a block. */
static void undo_screen_off(void)
{
    if (!s_applied) {
        return;
    }
    dcdc_restore();
    s_applied = false;
}

/* ---------------------------------------------------------------- measurement */

static int16_t mv_avg(void)
{
    int sum = 0, n = 0;
    for (int i = 0; i < 4; i++) {
        int v = axp_battery_mv();
        if (v > 0) {
            sum += v;
            n++;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return n ? (int16_t)(sum / n) : -1;
}

static void save(void)
{
    if (!s_nvs) {
        return;
    }
    nvs_set_u8(s_nvs, "on", s_active);
    nvs_set_u8(s_nvs, "pause", s_paused);
    nvs_set_i32(s_nvs, "blk", s_block);
    nvs_set_i32(s_nvs, "n", s_nrec);
    nvs_set_blob(s_nvs, "rec", s_rec, sizeof(s_rec));
    nvs_set_blob(s_nvs, "cur", &s_cur, sizeof(s_cur));
    nvs_commit(s_nvs);
}

static void set_status(void)
{
    if (s_active && s_paused) {
        snprintf(s_status, sizeof(s_status), "Sleep test paused at %d of %d: charge full, unplug", s_block + 1,
                 NBLOCKS);
    } else if (s_active) {
        snprintf(s_status, sizeof(s_status), "Sleep test: block %d of %d (%s)%s", s_block + 1, NBLOCKS,
                 VNAME[cur_variant()], s_pending ? ", starting" : "");
    } else {
        snprintf(s_status, sizeof(s_status), s_nrec ? "Sleep test: done (%d blocks)" : "Sleep test: not run",
                 s_nrec);
    }
}

static void add_rec(int16_t mv1, int8_t g1, uint16_t minutes, uint16_t screen_on_s, uint16_t asleep_pm)
{
    uint32_t now = (uint32_t)time(NULL);
    rec_t r = {
        .block = (uint8_t)s_block,
        .variant = cur_variant(),
        .usb = s_cur.usb,
        .flags = s_flags,
        .mv0 = s_cur.mv0,
        .mv1 = mv1,
        .g0 = s_cur.g0,
        .g1 = g1,
        .minutes = minutes,
        .screen_on_s = screen_on_s,
        .asleep_pm = asleep_pm,
        .t0 = s_cur.t0,
        .t1 = now,
    };
    if (s_nrec < MAX_REC) {
        s_rec[s_nrec++] = r;
    }
    evlog_add("sl_end", VNAME[r.variant], s_block, r.mv0 - r.mv1);
    ESP_LOGI(TAG, "block %d (%s): %d -> %d mV, gauge %d -> %d, %u min", s_block, VNAME[r.variant], r.mv0, r.mv1,
             r.g0, r.g1, r.minutes);
}

static void next_block(void)
{
    s_flags = 0;
    s_block++;
    memset(&s_cur, 0, sizeof(s_cur));
    if (s_block >= NBLOCKS) {
        s_active = false;
        s_pending = false;
        evlog_add("sl_done", "", s_nrec, 0);
    } else {
        s_pending = true;                                     /* begins at the next screen-off moment */
    }
    save();
    set_status();
}

/* ---------------------------------------------------------------- deep sleep */

static void enter_deep(void)
{
    bool bare = cur_variant() == V_BARE;
    ESP_LOGW(TAG, "%s sleep for %d min (BOOT wakes the watch)", bare ? "bare deep" : "deep", DEEP_S / 60);
    evlog_add("sl_deep", VNAME[cur_variant()], s_block, s_cur.mv0);
    if (bare) {
        uint8_t r0, r1, r2;
        if (axp_reg_get(R_DCDC, &r0) && axp_reg_get(R_LDO0, &r1) && axp_reg_get(R_LDO1, &r2)) {
            gpio_set_level(BSP_LCD_RST, 0);
            if (BOARD_PIN_TOUCH_RST >= 0) {
                gpio_set_level((gpio_num_t)BOARD_PIN_TOUCH_RST, 0);
            }
            s_rails[0] = r0;
            s_rails[1] = r1;
            s_rails[2] = r2;
            s_rails_magic = RAILS_MAGIC;                      /* before anything is switched off */
            axp_reg_set(R_DCDC, (uint8_t)(r0 & ~DCDC_2_4));
            axp_reg_set(R_LDO0, 0x00);
            axp_reg_set(R_LDO1, (uint8_t)(r2 & ~0x01));
            ESP_LOGW(TAG, "rails off: 80=%02X->%02X 90=%02X->00 91=%02X->%02X", r0, r0 & ~DCDC_2_4, r1, r2,
                     r2 & ~0x01);
        } else {
            ESP_LOGE(TAG, "PMIC unreadable: bare block runs as plain deep sleep");
        }
    }
    for (int i = 0; i < NHOLD; i++) {
        if (HOLD_PINS[i] >= 0) {
            gpio_hold_en((gpio_num_t)HOLD_PINS[i]);
        }
    }
    gpio_deep_sleep_hold_en();
    esp_sleep_enable_timer_wakeup((uint64_t)DEEP_S * 1000000ULL);
    esp_sleep_enable_ext0_wakeup((gpio_num_t)BOARD_PIN_BOOT, 0);
    vTaskDelay(pdMS_TO_TICKS(50));                            /* log line out */
    esp_deep_sleep_start();
}

/* The screen is off: start the pending block (and its variant). Does not return for a deep block. */
static void begin_block(void)
{
    if (s_paused) {
        return;
    }
    int rest = axp_rest_mv();
    if (!axp_vbus_good() && rest > 0 && rest < LOW_MV) {
        /* Battery low: stop between blocks, keep everything, carry on after a charge. */
        s_paused = true;
        save();
        set_status();
        evlog_add("sl_paus", "", s_block, rest);
        ESP_LOGW(TAG, "battery %d mV at rest: paused before block %d", rest, s_block);
        return;
    }
    if (is_deep(cur_variant()) && axp_vbus_good()) {
        snprintf(s_status, sizeof(s_status), "Sleep test: block %d of %d (%s) waits for USB unplug",
                 s_block + 1, NBLOCKS, VNAME[cur_variant()]);
        return;                                               /* stays pending */
    }
    s_pending = false;
    s_cur.t0 = (uint32_t)time(NULL);
    s_cur.mv0 = mv_avg();
    s_cur.g0 = (int8_t)axp_gauge_percent();
    s_cur.usb = axp_vbus_good();
    s_t0_us = esp_timer_get_time();
    lowpower_totals(&s_off0, &s_sleep0);
    save();
    set_status();
    evlog_add("sl_blk", VNAME[cur_variant()], s_block, s_cur.mv0);
    ESP_LOGI(TAG, "%s, battery %d mV, gauge %d%%", s_status, s_cur.mv0, s_cur.g0);
    if (is_deep(cur_variant())) {
        enter_deep();
    }
    apply();
}

static void end_light_block(void)
{
    int64_t now = esp_timer_get_time(), off, slept;
    lowpower_totals(&off, &slept);
    int64_t d_off = off - s_off0, d_t = now - s_t0_us;
    int16_t mv1 = mv_avg();                                   /* with the variant still in place */
    int8_t g1 = (int8_t)axp_gauge_percent();
    if (axp_vbus_good()) {
        s_cur.usb = 1;
    }
    undo_screen_off();
    add_rec(mv1, g1, (uint16_t)(d_t / 60000000), (uint16_t)((d_t - d_off) / 1000000),
            d_off > 0 ? (uint16_t)(1000 * (slept - s_sleep0) / d_off) : 0);
}

/* The deep block's end: one minute of light sleep after the restart, then the same kind of reading
 * that started it (ESP32 awake, display dark). 0.16.7 read during boot: 10-18 mV low. */
static void end_deep_block(void)
{
    int16_t mv1 = mv_avg();
    int8_t g1 = (int8_t)axp_gauge_percent();
    if (axp_vbus_good()) {
        s_cur.usb = 1;
    }
    s_deep_end = false;
    add_rec(mv1, g1, (uint16_t)(((uint32_t)time(NULL) - s_cur.t0) / 60), 0, 1000);
}

uint64_t sleeplab_us_until_due(void)
{
    if (!s_deep_end) {
        return UINT64_MAX;
    }
    int64_t d = s_settle_at - esp_timer_get_time();
    return d > 0 ? (uint64_t)d : 0;
}

/* Paused for a low battery: resume once it has been charged to full and unplugged, starting with
 * the baseline block before the next test block so that block still has a baseline on each side. */
static bool resume_if_charged(void)
{
    if (!s_paused) {
        return true;
    }
    if (axp_vbus_good() || axp_gauge_percent() < 95) {
        return false;
    }
    s_paused = false;
    if (cur_variant() != V_BASE && s_block > 0) {
        s_block--;
    }
    s_pending = true;
    save();
    set_status();
    evlog_add("sl_res", "", s_block, axp_rest_mv());
    return true;
}

/* ---------------------------------------------------------------- public */

void sleeplab_early(i2c_master_bus_handle_t bus)
{
    if (s_rails_magic == RAILS_MAGIC) {
        /* Back from the bare block (or reset during it): every rail on again before any driver
         * talks to the display, touch or sensors. */
        i2c_master_dev_handle_t axp = i2c_dev_add(bus, 0x34);
        if (axp) {
            i2c_reg_write(axp, R_DCDC, s_rails[0]);
            i2c_reg_write(axp, R_LDO0, s_rails[1]);
            i2c_reg_write(axp, R_LDO1, s_rails[2]);
            i2c_master_bus_rm_device(axp);
            vTaskDelay(pdMS_TO_TICKS(20));                    /* rails up before the panel reset */
            ESP_LOGW(TAG, "rails restored: 80=%02X 90=%02X 91=%02X", s_rails[0], s_rails[1], s_rails[2]);
        }
        s_rails_magic = 0;
    }
    s_cause = esp_sleep_get_wakeup_cause();
    if (s_cause != ESP_SLEEP_WAKEUP_TIMER && s_cause != ESP_SLEEP_WAKEUP_EXT0) {
        return;
    }
    /* Back from the deep-sleep block: release the pins before the display and touch drivers set
     * them, and give BOOT back to the digital GPIO matrix (ext0 made it an RTC pad). */
    gpio_deep_sleep_hold_dis();
    for (int i = 0; i < NHOLD; i++) {
        if (HOLD_PINS[i] >= 0) {
            gpio_hold_dis((gpio_num_t)HOLD_PINS[i]);
        }
    }
    rtc_gpio_deinit((gpio_num_t)BOARD_PIN_BOOT);
}

void sleeplab_init(void)
{
    if (!sleeplab_supported()) {
        return;
    }
    if (nvs_open("sleeplab", NVS_READWRITE, &s_nvs) != ESP_OK) {
        s_nvs = 0;
        set_status();
        return;
    }
    uint8_t on = 0, paused = 0, ver = 0;
    nvs_get_u8(s_nvs, "ver", &ver);
    if (ver != SEQ_VER) {
        /* Results of an earlier set (other variants under the same numbers): not comparable. */
        nvs_erase_all(s_nvs);
        nvs_set_u8(s_nvs, "ver", SEQ_VER);
        nvs_commit(s_nvs);
    }
    int32_t blk = 0, n = 0;
    size_t len = sizeof(s_rec), clen = sizeof(s_cur);
    nvs_get_u8(s_nvs, "on", &on);
    nvs_get_u8(s_nvs, "pause", &paused);
    nvs_get_i32(s_nvs, "blk", &blk);
    if (nvs_get_i32(s_nvs, "n", &n) == ESP_OK && n >= 0 && n <= MAX_REC &&
        nvs_get_blob(s_nvs, "rec", s_rec, &len) == ESP_OK) {
        s_nrec = (int)n;
    }
    if (nvs_get_blob(s_nvs, "cur", &s_cur, &clen) != ESP_OK) {
        memset(&s_cur, 0, sizeof(s_cur));
    }
    if (on && blk >= 0 && blk < NBLOCKS) {
        s_active = true;
        s_paused = paused;
        s_block = (int)blk;
        bool from_deep = is_deep(cur_variant()) && s_cur.t0 &&
                         (s_cause == ESP_SLEEP_WAKEUP_TIMER || s_cause == ESP_SLEEP_WAKEUP_EXT0);
        if (from_deep) {
            s_quiet = s_cause == ESP_SLEEP_WAKEUP_TIMER;       /* BOOT: the wearer wants the screen */
            s_flags = s_quiet ? 0 : F_BOOT;
            s_deep_end = true;                                 /* read after a minute of light sleep */
            s_settle_at = esp_timer_get_time() + SETTLE_US;
        } else {
            s_pending = true;                                  /* a restart repeats the interrupted block */
            memset(&s_cur, 0, sizeof(s_cur));
        }
    }
    set_status();
}

bool sleeplab_start(void)
{
    if (!sleeplab_supported() || !s_nvs) {
        snprintf(s_status, sizeof(s_status), "Sleep test: not available");
        return false;
    }
    memset(s_rec, 0, sizeof(s_rec));
    memset(&s_cur, 0, sizeof(s_cur));
    s_nrec = 0;
    s_block = 0;
    s_active = true;
    s_paused = false;
    s_pending = true;                                         /* first block starts at screen off */
    save();
    set_status();
    evlog_add("sl_strt", "", NBLOCKS, 0);
    return true;
}

void sleeplab_stop(void)
{
    if (!s_active) {
        return;
    }
    s_active = false;
    s_pending = false;
    save();
    snprintf(s_status, sizeof(s_status), "Sleep test: stopped (%d blocks)", s_nrec);
}

void sleeplab_screen_off(void)
{
    if (!s_active || s_deep_end || !resume_if_charged()) {
        return;                                               /* deep block: the tick ends it */
    }
    if (s_pending) {
        begin_block();
    } else {
        apply();
    }
}

void sleeplab_screen_on(void)
{
    if (!s_active || s_pending || !s_applied) {
        return;
    }
    dcdc_restore();                                           /* rails back before the panel wakes */
    s_applied = false;
}

void sleeplab_tick(void)
{
    if (!s_active) {
        return;
    }
    if (axp_vbus_good()) {
        s_cur.usb = 1;
    }
    if (!resume_if_charged()) {
        return;
    }
    if (s_deep_end) {
        if (esp_timer_get_time() < s_settle_at) {
            return;
        }
        end_deep_block();
        next_block();
        if (s_active) {
            begin_block();
        }
        return;
    }
    if (s_pending) {
        begin_block();
        return;
    }
    if (esp_timer_get_time() - s_t0_us < BLOCK_US) {          /* monotonic: clock corrections can't end it */
        return;
    }
    end_light_block();
    next_block();
    if (s_active) {
        begin_block();                                        /* the screen is off: start now */
    }
}

int sleeplab_hours(void)
{
    int64_t us = 0;
    for (int i = 0; i < NBLOCKS; i++) {
        us += is_deep((variant_t)SEQ[i]) ? (int64_t)DEEP_S * 1000000 : BLOCK_US + 5 * 60 * 1000000LL;
    }
    return (int)((us + 1800000000LL) / 3600000000LL);
}

void sleeplab_dump(void)
{
    if (!sleeplab_supported()) {
        return;
    }
    printf("SLEEPLAB,status,%s\n", s_status);
    printf("SLEEPLAB,block,variant,utc0,utc1,minutes,mv0,mv1,mv_per_h,gauge0,gauge1,screen_on_s,asleep_pct,usb,flags\n");
    for (int i = 0; i < s_nrec; i++) {
        const rec_t *r = &s_rec[i];
        double per_h = r->minutes ? (r->mv0 - r->mv1) * 60.0 / r->minutes : 0;
        printf("SLEEPLAB,%u,%s,%lu,%lu,%u,%d,%d,%.1f,%d,%d,%u,%.1f,%u,%u\n", r->block,
               r->variant <= V_BARE ? VNAME[r->variant] : "?", (unsigned long)r->t0, (unsigned long)r->t1, r->minutes,
               r->mv0, r->mv1, per_h, r->g0, r->g1, r->screen_on_s, r->asleep_pm / 10.0, r->usb, r->flags);
    }
    printf("SLEEPLAB,end\n");
}
