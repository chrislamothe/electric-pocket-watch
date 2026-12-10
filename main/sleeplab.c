#include "sleeplab.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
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
#include "touch.h"

static const char *TAG = "sleeplab";

#define BLOCK_S     (55 * 60)        /* light-sleep blocks end at the first 15-min housekeeping wake after this */
#define DEEP_S      (60 * 60)        /* the deep-sleep block's timer */
#define MAX_REC     24

typedef enum { V_BASE, V_DEEP, V_PINS, V_TOUCH, V_LCD } variant_t;
static const char *const VNAME[] = {"base", "deep", "pins", "touch", "lcd"};

static const uint8_t SEQ[] = {
    V_BASE, V_DEEP, V_BASE, V_PINS, V_BASE, V_TOUCH, V_BASE, V_LCD,
    V_BASE, V_DEEP, V_BASE, V_PINS, V_BASE, V_TOUCH, V_BASE, V_LCD, V_BASE,
};
#define NBLOCKS ((int)sizeof(SEQ))

typedef struct {
    uint8_t block, variant, usb, rsv;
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

static i2c_master_bus_handle_t s_bus;
static nvs_handle_t s_nvs;
static bool s_active, s_pending, s_applied, s_quiet;
static int s_block;
static cur_t s_cur;
static int64_t s_t0_us, s_off0, s_sleep0;
static rec_t s_rec[MAX_REC];
static int s_nrec;
static char s_status[64];
static esp_sleep_wakeup_cause_t s_cause;
static int s_early_mv = -1, s_early_g = -1;

/* Output pins whose level must survive deep sleep: panel and touch reset released (high), motor
 * and speaker amplifier off (low). */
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

/* ---------------------------------------------------------------- pins variant */

/* Pads ESP-IDF isolates (floats) in light sleep that face another chip: everything except the
 * buttons, I2C (14/15 on both boards), USB, flash/PSRAM (26-37), UART0 and the pins this firmware
 * drives in sleep. */
static bool pull_candidate(int pin)
{
    if (!GPIO_IS_VALID_GPIO(pin) || (pin >= 19 && pin <= 20) || (pin >= 22 && pin <= 37) || pin == 43 ||
        pin == 44 || pin == 14 || pin == 15 || pin == BOARD_PIN_BOOT || pin == BOARD_PIN_PWR || pin == BSP_LCD_RST ||
        pin == BOARD_PIN_TOUCH_RST || pin == BOARD_PIN_MOTOR || pin == BOARD_PIN_SPEAKER_PA ||
        pin == BOARD_PIN_IMU_INT) {
        return false;
    }
#ifdef BSP_I2C_SCL
    if (pin == BSP_I2C_SCL || pin == BSP_I2C_SDA) {
        return false;
    }
#endif
    return true;
}

static void pins_pull(bool down)
{
    int n = 0;
    for (int pin = 1; pin <= 48; pin++) {
        if (pull_candidate(pin)) {
            gpio_sleep_set_pull_mode((gpio_num_t)pin, down ? GPIO_PULLDOWN_ONLY : GPIO_FLOATING);
            n++;
        }
    }
    ESP_LOGI(TAG, "%d pads %s in sleep", n, down ? "pulled down" : "floating again");
}

/* ---------------------------------------------------------------- variants */

/* Screen just went off (panel in deep standby, touch asleep). */
static void apply(void)
{
    switch (cur_variant()) {
    case V_PINS:
        pins_pull(true);
        break;
    case V_TOUCH:
        gpio_set_level((gpio_num_t)BOARD_PIN_TOUCH_RST, 0);   /* driven in sleep (touch.c) */
        break;
    case V_LCD:
        gpio_set_level(BSP_LCD_RST, 0);                       /* driven in sleep (lowpower.c) */
        break;
    default:
        break;
    }
    s_applied = true;
}

/* Back to normal with the screen still off, at the end of a block. */
static void undo_screen_off(void)
{
    if (!s_applied) {
        return;
    }
    switch (cur_variant()) {
    case V_PINS:
        pins_pull(false);
        break;
    case V_TOUCH:
        touch_sleep_only(s_bus);                              /* release reset, sleep command */
        break;
    case V_LCD:
        lowpower_panel_restandby();                           /* release reset, back to deep standby */
        break;
    default:
        break;
    }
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
    nvs_set_i32(s_nvs, "blk", s_block);
    nvs_set_i32(s_nvs, "n", s_nrec);
    nvs_set_blob(s_nvs, "rec", s_rec, sizeof(s_rec));
    nvs_set_blob(s_nvs, "cur", &s_cur, sizeof(s_cur));
    nvs_commit(s_nvs);
}

static void set_status(void)
{
    if (s_active) {
        snprintf(s_status, sizeof(s_status), "Sleep test: block %d of %d (%s)%s", s_block + 1, NBLOCKS,
                 VNAME[cur_variant()], s_pending ? ", starting" : "");
    } else {
        snprintf(s_status, sizeof(s_status), s_nrec ? "Sleep test: done (%d blocks)" : "Sleep test: not run",
                 s_nrec);
    }
}

static void add_rec(int16_t mv1, int8_t g1, uint16_t screen_on_s, uint16_t asleep_pm)
{
    uint32_t now = (uint32_t)time(NULL);
    rec_t r = {
        .block = (uint8_t)s_block,
        .variant = cur_variant(),
        .usb = s_cur.usb,
        .mv0 = s_cur.mv0,
        .mv1 = mv1,
        .g0 = s_cur.g0,
        .g1 = g1,
        .minutes = (uint16_t)((now - s_cur.t0) / 60),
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
    ESP_LOGW(TAG, "deep sleep for %d min (BOOT wakes the watch)", DEEP_S / 60);
    evlog_add("sl_deep", "", s_block, s_cur.mv0);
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
    if (cur_variant() == V_DEEP && axp_vbus_good()) {
        snprintf(s_status, sizeof(s_status), "Sleep test: block %d of %d (deep) waits for USB unplug",
                 s_block + 1, NBLOCKS);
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
    if (cur_variant() == V_DEEP) {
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
    add_rec(mv1, g1, (uint16_t)((d_t - d_off) / 1000000), d_off > 0 ? (uint16_t)(1000 * (slept - s_sleep0) / d_off) : 0);
}

/* ---------------------------------------------------------------- public */

void sleeplab_early(i2c_master_bus_handle_t bus)
{
    s_bus = bus;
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
    /* Battery now, with the ESP32 awake and the display still dark: the same load as the reading
     * that started the block. The PMIC driver is not up yet: read 0x34/0x35 and 0xA4 directly. */
    i2c_master_dev_handle_t dev = i2c_dev_add(bus, 0x34);
    if (!dev) {
        return;
    }
    int sum = 0, n = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t h1 = 0, l = 0, h2 = 0;
        if (i2c_reg_read(dev, 0x34, &h1, 1) == ESP_OK && i2c_reg_read(dev, 0x35, &l, 1) == ESP_OK &&
            i2c_reg_read(dev, 0x34, &h2, 1) == ESP_OK && (h1 & 0x1F) == (h2 & 0x1F)) {
            sum += ((h2 & 0x1F) << 8) | l;
            n++;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    uint8_t g = 0;
    if (i2c_reg_read(dev, 0xA4, &g, 1) == ESP_OK) {
        s_early_g = g > 100 ? 100 : g;
    }
    s_early_mv = n ? sum / n : -1;
    i2c_master_bus_rm_device(dev);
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
    uint8_t on = 0;
    int32_t blk = 0, n = 0;
    size_t len = sizeof(s_rec), clen = sizeof(s_cur);
    nvs_get_u8(s_nvs, "on", &on);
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
        s_block = (int)blk;
        bool from_deep = cur_variant() == V_DEEP && s_cur.t0 &&
                         (s_cause == ESP_SLEEP_WAKEUP_TIMER || s_cause == ESP_SLEEP_WAKEUP_EXT0);
        if (from_deep) {
            add_rec((int16_t)s_early_mv, (int8_t)s_early_g, 0, 1000);
            s_quiet = s_cause == ESP_SLEEP_WAKEUP_TIMER;       /* BOOT: the wearer wants the screen */
            next_block();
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
    if (!s_active) {
        return;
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
    /* touch and lcd: the screen-on path pulses the resets itself; only the pads need undoing. */
    if (cur_variant() == V_PINS) {
        pins_pull(false);
    }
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
    if (s_pending) {
        begin_block();
        return;
    }
    if ((uint32_t)time(NULL) - s_cur.t0 < BLOCK_S) {
        return;
    }
    end_light_block();
    next_block();
    if (s_active) {
        begin_block();                                        /* the screen is off: start now */
    }
}

void sleeplab_dump(void)
{
    if (!sleeplab_supported()) {
        return;
    }
    printf("SLEEPLAB,status,%s\n", s_status);
    printf("SLEEPLAB,block,variant,utc0,utc1,minutes,mv0,mv1,mv_per_h,gauge0,gauge1,screen_on_s,asleep_pct,usb\n");
    for (int i = 0; i < s_nrec; i++) {
        const rec_t *r = &s_rec[i];
        double per_h = r->minutes ? (r->mv0 - r->mv1) * 60.0 / r->minutes : 0;
        printf("SLEEPLAB,%u,%s,%lu,%lu,%u,%d,%d,%.1f,%d,%d,%u,%.1f,%u\n", r->block,
               r->variant <= V_LCD ? VNAME[r->variant] : "?", (unsigned long)r->t0, (unsigned long)r->t1, r->minutes,
               r->mv0, r->mv1, per_h, r->g0, r->g1, r->screen_on_s, r->asleep_pm / 10.0, r->usb);
    }
    printf("SLEEPLAB,end\n");
}
