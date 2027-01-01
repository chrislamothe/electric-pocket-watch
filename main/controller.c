#include "controller.h"

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "bsp/esp-bsp.h"
#include "esp_lv_adapter.h"
#include "axp.h"
#include "battery.h"
#include "battlog.h"
#include "buttons.h"
#include "faces.h"
#include "net.h"
#include "settings.h"
#include "settings_ui.h"
#include "touch.h"
#include "clock.h"
#include "evlog.h"
#include "splash.h"
#include "lowpower.h"
#include "usb_link.h"

static const char *TAG = "ctl";

static bool s_screen_on = false;
static uint32_t s_awake_ms = CONFIG_WATCH_AWAKE_MS;
static bool s_lvgl_paused = false;

/* While charging (setting "chg_on", default on) the screen does not time out: after the normal
 * screen-on time it dims to CHARGE_DIM_PCT and stays on; a button press brings it back to full
 * brightness. Plugging in also turns the screen on. BOOT still turns it off. */
#define CHARGE_DIM_PCT 20
static bool s_vbus;                  /* USB power, as last seen */
static bool s_chg_on = true;         /* setting, re-read periodically while the screen is on */
static bool s_dimmed;                /* dimmed by the charging rule */
static int s_bright = CONFIG_WATCH_BRIGHTNESS;

static void set_brightness(int pct);

/* ---------------------------------------------------------------- empty battery */

static void power_off_empty(int rest_mv)
{
    ESP_LOGW(TAG, "battery empty (%d mV at rest): powering off", rest_mv);
    battlog_sample("empty");
    bool dark = s_lvgl_paused;                       /* found with the screen off, or by the BOOT press that wakes it */
    lowpower_screen_on();                            /* nothing to do unless the panel is in deep standby */
    if (dark) {
        esp_lv_adapter_resume();
        s_lvgl_paused = false;
    }
    splash_message("Battery empty", "Charge to turn on");
    if (dark) {
        lowpower_screen_show();
    }
    vTaskDelay(pdMS_TO_TICKS(3000));
    set_brightness(0);
    clock_rtc_hold(true);                            /* the RTC keeps running: no access cut in half */
    axp_power_off();
    vTaskDelay(pdMS_TO_TICKS(1000));
    /* Still running: the PMIC ignored the command. Sleep until a button rather than drain further. */
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);      /* light sleep's timer would restart the watch */
#if BOARD_PIN_PWR >= 0
    ESP_LOGE(TAG, "PMIC power-off failed; deep sleep until PWR");
    esp_sleep_enable_ext0_wakeup((gpio_num_t)BOARD_PIN_PWR, 1);
#else
    ESP_LOGE(TAG, "PMIC power-off failed; deep sleep until BOOT");
    esp_sleep_enable_ext0_wakeup(PIN_BOOT, 0);
#endif
    esp_deep_sleep_start();
}

/* rest_mv: a screen-off reading, or a screen-on one corrected by AXP_SCREEN_SAG_MV. */
static void check_empty(int rest_mv)
{
    static int low;
    if (rest_mv <= 0 || rest_mv > BATTLOG_EMPTY_MV || axp_vbus_good()) {
        low = 0;
        return;
    }
    if (++low >= 2) {
        power_off_empty(rest_mv);
    }
}

void controller_check_empty_at_boot(void)
{
    /* After an empty-battery shutdown the cell recovers a little; booting on that just browns out
     * minutes later. Require BATTLOG_RESTART_MV then, BATTLOG_EMPTY_MV otherwise. */
    int need = battlog_last_run_ended_empty() ? BATTLOG_RESTART_MV : BATTLOG_EMPTY_MV;
    for (int i = 0; i < 2; i++) {                    /* splash is lit: screen-on readings */
        int mv = axp_battery_mv();
        if (axp_vbus_good() || mv <= 0 || mv + AXP_SCREEN_SAG_MV > need) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    power_off_empty(axp_battery_mv() + AXP_SCREEN_SAG_MV);
}

/* ---------------------------------------------------------------- screen */

/* The brightness DCS command goes over the same QSPI link as the pixel data; send it while
 * holding the LVGL lock so it never lands in the middle of a render/flush cycle. */
static void set_brightness(int pct)
{
    bool locked = bsp_display_lock(1000) == ESP_OK;
    bsp_display_brightness_set(pct);
    if (locked) {
        bsp_display_unlock();
    }
}

static void touch_activity(void)
{
    if (bsp_display_lock(500) == ESP_OK) {
        lv_display_trigger_activity(NULL);
        bsp_display_unlock();
    }
}

static void screen_on(const char *why)
{
    static bool s_booted;
    if (s_booted) {
        axp_rest_update();                            /* display still dark: light-load reading */
    } else {
        axp_rest_set_loaded(axp_battery_mv());        /* boot: splash already lit */
        s_booted = true;
    }
    check_empty(axp_rest_mv());
    int pct = axp_display_percent(NULL);
    ESP_LOGI(TAG, "battery %d mV, gauge %d%%, charge state %d", axp_battery_mv(), axp_gauge_percent(),
             axp_charge_state());
    evlog_add("scr_on", why, pct, axp_vbus_good());
    ESP_LOGI(TAG, "screen ON (%s), battery %d%%, VBUS %d, internal DMA free %u (largest %u)", why, pct,
             axp_vbus_good(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    lowpower_off_end();
    /* The LVGL worker rests while the screen is dark: a display lock that stays taken means it hung. */
    if (bsp_display_lock(5000) != ESP_OK) {
        evlog_add("lvstuck", why, 0, 0);
        ESP_LOGE(TAG, "display lock stuck: restarting");
        esp_restart();
    }
    bsp_display_unlock();
    lowpower_screen_on();                            /* panel out of deep standby, still dark */
    if (s_lvgl_paused) {
        esp_lv_adapter_resume();                     /* restart the LVGL worker and its tick */
        s_lvgl_paused = false;
    }
    clock_display_wake();                            /* anchor to the RTC before any time is drawn */
    faces_set_active(true);                          /* draws the current time first */
    lowpower_screen_show();                          /* full frame in panel memory, then DISPON */
    s_bright = settings_get_int("bright", CONFIG_WATCH_BRIGHTNESS);
    set_brightness(s_bright);
    s_dimmed = false;
    s_chg_on = settings_get_int("chg_on", 1) != 0;
    s_awake_ms = (uint32_t)settings_get_int("awake_s", CONFIG_WATCH_AWAKE_MS / 1000) * 1000;
    touch_activity();
    s_screen_on = true;
}

static void screen_off(const char *why)
{
    ESP_LOGI(TAG, "screen OFF (%s)", why);
    evlog_add("scr_off", why, (int32_t)s_awake_ms, 0);
    settings_ui_close();
    touch_set_active(false);
    touch_wait_settled(300);                         /* touch controller asleep before light sleep */
    set_brightness(0);
    faces_set_active(false);
    /* Stop the LVGL worker (waits for any flush in progress) before light sleep, as the
     * esp_lvgl_adapter README prescribes for custom sleep flows. */
    if (esp_lv_adapter_pause(500) == ESP_OK) {
        s_lvgl_paused = true;
    } else {
        ESP_LOGW(TAG, "LVGL pause timed out");
    }
    lowpower_screen_off();                           /* panel deep standby */
    lowpower_off_begin();
    s_screen_on = false;
}

/* ---------------------------------------------------------------- USB power */

/* Returns true when USB power has just been connected. */
static bool vbus_poll(void)
{
    bool usb = axp_vbus_good();
    if (usb == s_vbus) {
        return false;
    }
    s_vbus = usb;
    ESP_LOGI(TAG, "USB power %s", usb ? "connected" : "removed");
    if (!usb) {
        /* The last reading was the elevated charging voltage: replace it now. */
        if (s_screen_on && s_bright > 0) {
            axp_rest_set_loaded(axp_battery_mv());
        } else {
            axp_rest_update();
        }
    }
    if (s_screen_on) {
        faces_battery_refresh();
    }
    return usb;
}

static void restore_from_dim(void)
{
    if (s_dimmed) {
        set_brightness(s_bright);
        s_dimmed = false;
    }
}

/* ---------------------------------------------------------------- power off (Settings) */

/* Settings > System > Power off. The PMIC is told to power off (0x10 bit0, the same path as the
 * empty-battery shutdown); PWR or USB turns it on again. The request is raised from the LVGL callback
 * and carried out here, outside the display lock. (Holding PWR for 6 s makes the PMIC cut the power
 * without the firmware, a way out of any hang: see axp_configure_power_key().) */
static volatile bool s_power_off_req;

void controller_request_power_off(void)
{
    s_power_off_req = true;
}

static void power_off_now(void)
{
    s_power_off_req = false;
    ESP_LOGW(TAG, "power off from Settings");
    evlog_add("off_req", "settings", axp_battery_mv(), 0);
    settings_ui_close();
    faces_show_status("Powering off", 0);
    battlog_sample("off");
    vTaskDelay(pdMS_TO_TICKS(1000));
    set_brightness(0);
    clock_rtc_hold(true);                            /* the RTC keeps running: no access cut in half */
    axp_power_off();
    vTaskDelay(pdMS_TO_TICKS(1000));
    clock_rtc_hold(false);
    ESP_LOGE(TAG, "PMIC power-off failed");
    faces_show_status("Power-off failed", 3000);
    set_brightness(s_bright);
    buttons_sync_and_consume();
}

/* ---------------------------------------------------------------- screen-on loop */

static void run_screen_on(void)
{
    uint32_t n = 0;
    while (s_screen_on) {
        esp_task_wdt_reset();
        if (s_power_off_req) {
            power_off_now();
        }
        /* 0.16.5 map: BOOT = screen on/off (in Settings: back to the face; a second BOOT turns the
         * screen off). PWR: short = next face (Settings: next item),
         * double = open/close Settings, long = select in Settings. While dimmed (charging), the
         * first press of either button only brightens. */
        btn_evt_t ev = buttons_poll();
        if (ev != BTN_EVT_NONE && s_dimmed) {
            ESP_LOGI(TAG, "button: undim");
            restore_from_dim();
            touch_activity();
            ev = BTN_EVT_NONE;
        }
        switch (ev) {
        case BTN_BOOT_SHORT:
            if (settings_ui_is_open()) {
                ESP_LOGI(TAG, "BOOT in Settings: back to the face");
                settings_ui_close();
                touch_activity();
                break;
            }
            screen_off("BOOT");
            return;
        case BTN_PWR_SHORT:
            if (settings_ui_is_open()) {
                settings_ui_next();                      /* move the highlight */
            } else {
                ESP_LOGI(TAG, "PWR short: next face");
                faces_next();
            }
            touch_activity();
            break;
        case BTN_PWR_DOUBLE:
            ESP_LOGI(TAG, "PWR double: settings");
            settings_ui_toggle();
            touch_activity();
            break;
        case BTN_PWR_LONG:
            if (settings_ui_is_open()) {
                settings_ui_select();                    /* activate the highlighted item */
                buttons_sync_and_consume();
                touch_activity();
            }
            break;
        default:
            break;
        }
        if (settings_ui_busy()) {
            touch_activity();                        /* keep the screen on during a Settings job */
        }
        if ((++n % 20) == 0) {                       /* every ~200 ms */
            uint32_t idle = 0;
            if (bsp_display_lock(1000) == ESP_OK) {
                idle = lv_display_get_inactive_time(NULL);
                bsp_display_unlock();
            }
            if (battlog_due()) {
                battlog_sample("awake");             /* keeps logging with the screen always on */
                if (s_awake_ms == 0) {
                    axp_rest_set_loaded(axp_battery_mv());   /* always on: no dark reading exists */
                    check_empty(axp_rest_mv());
                }
            }
            if (((n / 20) % 25) == 0) {
                s_chg_on = settings_get_int("chg_on", 1) != 0;   /* every ~5 s: follows the settings */
                if (!s_dimmed) {
                    s_bright = settings_get_int("bright", CONFIG_WATCH_BRIGHTNESS);
                }
                /* The screen stays on while charging, all night perhaps: the auto sync runs then too, as long
                 * as nobody is using the watch. */
                if (s_vbus && (s_dimmed || s_awake_ms == 0) && !settings_ui_is_open()) {
                    clock_background();
                }
            }
            bool was_usb = s_vbus;
            if (vbus_poll()) {
                usb_link_cable(USB_SCREEN_ON);
            }
            battery_poll(s_vbus);
            usb_link_poll(s_vbus);
            if (s_vbus != was_usb) {
                touch_activity();                    /* plugged or unplugged: restart the timer */
                restore_from_dim();
                idle = 0;
            }
            uint32_t limit = settings_ui_is_open() ? 60000 : s_awake_ms;   /* longer while in Settings */
            bool timed_out = s_awake_ms > 0 && idle >= limit;
            if (s_vbus && s_chg_on) {
                if (timed_out && !s_dimmed) {
                    ESP_LOGI(TAG, "charging: screen dimmed");
                    set_brightness(s_bright < CHARGE_DIM_PCT ? s_bright : CHARGE_DIM_PCT);
                    s_dimmed = true;
                } else if (!timed_out && s_dimmed) {
                    restore_from_dim();              /* button pressed */
                }
            } else if (timed_out) {
                evlog_add("idle", settings_ui_is_open() ? "settings" : "face", (int32_t)idle, (int32_t)limit);
                restore_from_dim();
                screen_off("timeout");
                return;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ---------------------------------------------------------------- screen-off cycle */

/* 0.16.5: only BOOT wakes the screen. PWR is not a wake source on any board, so the 1.75 / 1.75-B
 * (PWR behind the I/O expander) no longer wakes every second to read it, and a PWR press with the
 * screen off does nothing. BOOT is GPIO0 on every board and wakes light sleep directly.
 *
 * A BOOT that reads pressed for 3 s when the screen goes off is treated as stuck (or leaning on
 * something in a pocket): it is ignored as a wake source until it reads released again, instead of
 * waking the screen over and over. */
static bool s_ignore_boot;
static uint32_t s_false_wakes;

static bool boot_wake(void)
{
    bool boot = buttons_boot_down_raw();
    if (s_ignore_boot && !boot) {
        s_ignore_boot = false;
        ESP_LOGI(TAG, "BOOT released: wakes the screen again");
    }
    return boot && !s_ignore_boot;
}

/* A press must hold for 50 ms to count: a glitch on the pin does not light the screen. */
static bool wake_confirmed(void)
{
    for (int i = 0; i < 5; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (!boot_wake()) {
            s_false_wakes++;
            evlog_add("glitch", "BOOT", (int32_t)s_false_wakes, 0);
            ESP_LOGW(TAG, "BOOT glitch ignored (%lu so far)", (unsigned long)s_false_wakes);
            return false;
        }
    }
    return true;
}

static void wait_buttons_released(int max_ms)
{
    for (int t = 0; t < max_ms && (buttons_boot_down_raw() || buttons_pwr_down_raw()); t += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* USB power cannot wake the chip on any board (the PMIC's interrupt goes nowhere). A computer can, through the data
 * lines (usb_link.h); for a charger the watch has to look. Not more often than this: the 1.75-B, lying untouched,
 * drained twice as fast while it woke every second (0.16.2 against 0.17 and 0.18, same battery). So a wake-up takes
 * up to 5 mC, far more than its 2 ms awake explain, and one a minute up to 2 mAh a day. */
#define USB_LOOK_US 60000000ULL

static bool s_by_computer;           /* the last sleep was ended by a computer on the USB cable */

/* Light sleep until BOOT (low), a computer on the USB cable, the battery-log sample, the look for USB power, or the
 * clock (1.75C sleep cap, auto sync). While USB power is present the watch only idles, so the serial log survives,
 * unless CONFIG_WATCH_SLEEP_ON_USB is set. Returns true when BOOT is pressed. */
static bool wait_for_wake(void)
{
    s_by_computer = false;
    bool usb = axp_vbus_good();
    if (usb != s_vbus) {
        vTaskDelay(pdMS_TO_TICKS(10));
        return boot_wake();                          /* plugged or unplugged since the last look: first deal with it */
    }
#ifdef CONFIG_WATCH_SLEEP_ON_USB
    bool light = true;
#else
    bool light = !usb;
#endif
    if (net_busy()) {
        light = false;                               /* Wi-Fi is in use: idle instead of sleeping */
    }
    if (light) {
        if (!s_ignore_boot) {
            gpio_wakeup_enable(PIN_BOOT, GPIO_INTR_LOW_LEVEL);
            esp_sleep_enable_gpio_wakeup();
        }
        uint64_t wake_us = battlog_us_until_due();              /* battery log sample */
        uint64_t time_us = clock_us_until_due();                /* 1.75C sleep cap, scheduled sync */
        if (time_us < wake_us) {
            wake_us = time_us < 1000 ? 1000 : time_us;
        }
        if (wake_us > USB_LOOK_US) {
            wake_us = USB_LOOK_US;
        }
        if (s_ignore_boot && wake_us > 1000000) {
            wake_us = 1000000;                                  /* look for the stuck button's release */
        }
        esp_sleep_enable_timer_wakeup(wake_us);
        lowpower_sleep_begin();
        if (!usb && !s_ignore_boot) {
            usb_link_sleep_begin();
        }
        esp_err_t r = clock_light_sleep();           /* sleep-clock error removed from the bridge */
        lowpower_sleep_end(r == ESP_OK);
        gpio_wakeup_disable(PIN_BOOT);
        s_by_computer = usb_link_sleep_end(r);
        if (s_by_computer) {
            return boot_wake();
        }
        if (r == ESP_ERR_INVALID_STATE) {
            vTaskDelay(pdMS_TO_TICKS(50));           /* clock reading the RTC (up to 1.3 s), or a wake level active */
        } else if (r != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    } else {
        for (int i = 0; i < 20 && !boot_wake(); i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    bool w = boot_wake();
    if (!w && battlog_due()) {
        battlog_sample(light ? "sleep" : "idle");
        check_empty(axp_rest_mv());
        if (light) {
            clock_note_temp(axp_die_temp_c10());     /* the sleep clock's rate depends on it */
        }
    }
    return w;
}

static void run_screen_off(void)
{
    wait_buttons_released(3000);                     /* a held BOOT would reject every sleep */
    if (buttons_boot_down_raw()) {
        s_ignore_boot = true;
        evlog_add("stuck", "BOOT", 0, 0);
        ESP_LOGW(TAG, "BOOT reads pressed 3 s after screen off: ignored until released");
    }
    while (!s_screen_on) {
        esp_task_wdt_reset();
        bool w = wait_for_wake();
        clock_background();                          /* auto sync, if on and due */
        bool plugged = vbus_poll();
        battery_poll(s_vbus);
        if (plugged) {
            usb_link_cable(s_by_computer ? USB_BY_COMPUTER : w ? USB_BY_BOOT : USB_BY_LOOK);
        }
        usb_link_poll(s_vbus);
        if (plugged && settings_get_int("chg_on", 1)) {
            buttons_sync_and_consume();
            battlog_note_wake(BATTLOG_WAKE_USB);
            screen_on("USB connected");
            break;
        }
        if (w && wake_confirmed()) {
            buttons_sync_and_consume();              /* this press only wakes the screen */
            battlog_note_wake(BATTLOG_WAKE_BOOT);
            screen_on("BOOT");
            s_ignore_boot = false;
        }
    }
}

void controller_run(void)
{
    /* The idle tasks catch code that spins; this catches a main loop that is blocked for good. */
    esp_err_t e = esp_task_wdt_add(NULL);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "main loop not watched: %s", esp_err_to_name(e));
    }
    s_vbus = axp_vbus_good();
    if (s_vbus) {
        usb_link_cable(USB_AT_START);
    }
    screen_on("boot");
    while (1) {
        if (s_screen_on) {
            run_screen_on();
        } else {
            run_screen_off();
        }
    }
}
