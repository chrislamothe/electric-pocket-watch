/*
 * Settings menu drawn over the face. Touch works here and only here (main/touch.c wakes the
 * controller while the menu is open); the PWR button works it too (0.16.5):
 *
 *   PWR short  = move the highlight to the next item
 *   PWR hold   = activate the highlighted item
 *   PWR double = open / close the menu
 *   BOOT short = close the menu, back to the watch face (a second BOOT turns the screen off)
 *
 *   Settings ─┬─ Favorite faces ── every face with a star: selecting a face saves or removes it
 *             ├─ Wi-Fi ─────┬─ status block (radio, saved network, last sync) - live
 *             │             ├─ Set time now
 *             │             ├─ Open Wi-Fi: On/Off
 *             │             └─ Forget network
 *             ├─ Time ──────┬─ status block (source, accuracy, calibration, last check) - live
 *             │             ├─ Sync now
 *             │             ├─ Time zone ── region ── city (its time is shown), or a fixed UTC offset
 *             │             ├─ Set by hand ── +-1 hour / minute, seconds to :00 now, +-1 day / month
 *             │             ├─ Auto sync: On/Off - once a day (1.75C: every 6 h), saved network, screen off or charging
 *             │             ├─ Auto-calibrate: On/Off, Reset calibration (1.75C: sleep clock; RTC boards: RTC trim)
 *             ├─ Display ───┬─ Brightness: 20..100 %
 *             │             ├─ Screen on: 5/10/20/30 s / always
 *             │             ├─ On while charging
 *             │             └─ Battery indicator
 *             ├─ System ────┬─ status block, send log, power off, restart,
 *             │             └─ factory reset
 *             └─ Close
 *
 * A Wi-Fi network is saved from the install web page over USB (Improv, main/improv.c).
 *
 * Pages are rebuilt through lv_async_call so a button is never deleted from inside its own
 * callback. Time sync runs on a worker task; its result returns to the LVGL thread through
 * lv_async_call under the display lock. A 1 s LVGL timer refreshes the Wi-Fi status text.
 * Content stays inside a ~320 px column so it fits the round 466 px panels (and the 410 px wide 2.06).
 */
#include "settings_ui.h"
#include "touch.h"
#include "clock.h"
#include "clock_rtc.h"
#include "controller.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "axp.h"
#include "battlog.h"
#include "lowpower.h"
#include "version.h"
#include "board.h"
#include "bsp/esp-bsp.h"
#include "faces.h"
#include "net.h"
#include "settings.h"

static const char *TAG = "settings_ui";

#define COL_BG      0x0B0A08
#define COL_ITEM    0x24201A
#define COL_ITEM_PR 0x3A3428
#define COL_TEXT    0xEFE8D6
#define COL_DIM     0xA89F88
#define COL_BRASS   0xC9A04A
#define COL_GOOD    0x7FB069
#define COL_BAD     0xD9734E

typedef enum { PAGE_MAIN, PAGE_FACES, PAGE_WIFI, PAGE_DISPLAY, PAGE_SYSTEM, PAGE_TIME, PAGE_SETTIME, PAGE_REGIONS, PAGE_ZONES } page_t;
typedef enum { JOB_SYNC } job_type_t;

typedef struct {
    job_type_t type;
} job_t;

typedef struct {
    job_type_t type;
    net_result_t result;
} job_result_t;

static lv_obj_t *s_panel;           /* NULL when closed */
static lv_obj_t *s_status;          /* bottom status line */
static lv_obj_t *s_list;
static lv_obj_t *s_wifi_info;       /* live status block on the Wi-Fi page */
static lv_obj_t *s_wifi_sub;        /* second line of the Wi-Fi item on the main page */
static lv_obj_t *s_time_info;       /* live block on the Time and Set-by-hand pages */
static lv_timer_t *s_refresh;
static page_t s_page;
static QueueHandle_t s_jobs;
static volatile bool s_busy;
static int s_focus;                 /* index of the highlighted button on this page */
static char s_note[64];             /* one-shot message for the next page build */
static bool s_reset_armed;          /* factory reset needs a second activation */
static bool s_off_armed;            /* power off needs a second activation */
static int s_region;                /* the one PAGE_ZONES lists */
static int s_zones_min;             /* minute shown there */

static const int AWAKE_CHOICES[] = {5, 10, 20, 30, 0};   /* 0 = always on */
static const int BRIGHT_CHOICES[] = {20, 40, 60, 80, 100};
#define BRIGHT_COUNT ((int)(sizeof(BRIGHT_CHOICES) / sizeof(BRIGHT_CHOICES[0])))
#define HINT "Touch, or PWR: next / hold: select / 2x: close"
#define AWAKE_COUNT ((int)(sizeof(AWAKE_CHOICES) / sizeof(AWAKE_CHOICES[0])))

static void go(page_t page);

static void forget_panel(void)
{
    touch_set_active(false);                        /* every way of closing the menu ends here */
    if (s_refresh) {
        lv_timer_delete(s_refresh);
        s_refresh = NULL;
    }
    s_panel = NULL;
    s_status = NULL;
    s_list = NULL;
    s_wifi_info = NULL;
    s_wifi_sub = NULL;
    s_time_info = NULL;
}

/* ---------------------------------------------------------------- status text */

static void fmt_clock_at(const tz_zone_t *z, long long epoch, char *buf, size_t len)
{
    struct tm tm;
    clock_local_at(z, epoch, &tm);
    int h = tm.tm_hour % 12;
    snprintf(buf, len, "%d:%02d %s", h ? h : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
}

static void fmt_clock(long long epoch, char *buf, size_t len)
{
    fmt_clock_at(clock_zone(), epoch, buf, len);
}

/* "Los Angeles, UTC-8" */
static void zone_text(char *buf, size_t len)
{
    const tz_zone_t *z = clock_zone();
    int64_t utc;
    clock_utc_us(&utc);
    char off[16];
    tz_offset_text(tz_offset_min(z, utc / 1000000), off, sizeof(off));
    if (strcmp(off, z->name) == 0) {
        snprintf(buf, len, "%s, %s", off, z->note);
    } else {
        snprintf(buf, len, "%s, %s", z->name, off);
    }
}

/* Second line of a zone in the list: what a clock there shows now, so the right one is easy to tell. */
static void zone_line(const tz_zone_t *z, char *buf, size_t len)
{
    int64_t utc;
    char t[16];
    if (clock_utc_us(&utc)) {
        fmt_clock_at(z, utc / 1000000, t, sizeof(t));
    } else {
        tz_offset_text(z->std_min, t, sizeof(t));
    }
    snprintf(buf, len, "%s, %s", z->note, t);
}

/* One-line summary for the main menu. */
static void wifi_summary(char *buf, size_t len, uint32_t *color)
{
    net_status_t st;
    net_get_status(&st);
    char ssid[33];
    bool saved = settings_get_str("ssid", ssid, sizeof(ssid));
    *color = COL_DIM;
    if (st.radio == NET_RADIO_SCANNING) {
        snprintf(buf, len, "Scanning...");
    } else if (st.radio != NET_RADIO_OFF) {
        snprintf(buf, len, "%s %s", st.radio == NET_RADIO_CONNECTED ? "Connected:" : "Joining", st.radio_ssid);
        *color = COL_BRASS;
    } else if (st.last_sync) {
        char t[16];
        fmt_clock(st.last_sync, t, sizeof(t));
        snprintf(buf, len, "Synced %s", t);
        *color = COL_GOOD;
    } else if (st.have_result) {
        snprintf(buf, len, "Last sync failed");
        *color = COL_BAD;
    } else if (saved) {
        snprintf(buf, len, "%s, not synced yet", ssid);
    } else {
        snprintf(buf, len, "Not set up");
        *color = COL_BAD;
    }
}

/* Multi-line block for the Wi-Fi page. */
static void wifi_details(char *buf, size_t len)
{
    net_status_t st;
    net_get_status(&st);
    char ssid[33], line[80];
    size_t o = 0;

    switch (st.radio) {
    case NET_RADIO_OFF:        snprintf(line, sizeof(line), "Radio: off"); break;
    case NET_RADIO_SCANNING:   snprintf(line, sizeof(line), "Radio: scanning"); break;
    case NET_RADIO_CONNECTING: snprintf(line, sizeof(line), "Radio: joining %s", st.radio_ssid); break;
    case NET_RADIO_CONNECTED:  snprintf(line, sizeof(line), "Radio: connected to %s", st.radio_ssid); break;
    }
    o += snprintf(buf + o, len - o, "%s\n", line);

    if (settings_get_str("ssid", ssid, sizeof(ssid))) {
        o += snprintf(buf + o, len - o, "Saved: %s\n", ssid);
    } else {
        o += snprintf(buf + o, len - o, "Saved: none\n");
    }

    char t[16];
    if (st.last_sync) {
        fmt_clock(st.last_sync, t, sizeof(t));
        o += snprintf(buf + o, len - o, "Clock synced %s", t);
        if (st.have_result && st.last_attempt != st.last_sync) {
            fmt_clock(st.last_attempt, t, sizeof(t));
            o += snprintf(buf + o, len - o, "\nLast try %s: %s", t, net_result_text(st.last_result));
        } else if (st.last_ssid[0]) {
            o += snprintf(buf + o, len - o, " via %s", st.last_ssid);
        }
    } else if (st.have_result) {
        fmt_clock(st.last_attempt, t, sizeof(t));
        o += snprintf(buf + o, len - o, "Last try %s: %s", t, net_result_text(st.last_result));
    } else {
        o += snprintf(buf + o, len - o, "Clock not synced since power-on");
    }
}

static void time_details(char *buf, size_t len)
{
    if (s_page == PAGE_SETTIME) {
        struct tm tm;
        if (clock_local(&tm)) {
            strftime(buf, len, "%a %Y-%m-%d\n%H:%M:%S", &tm);
        } else {
            snprintf(buf, len, "Not set\nPress a +/- item to start");
        }
        return;
    }
    clock_summary(buf, len);
}

static void refresh_cb(lv_timer_t *t)
{
    (void)t;
    char buf[400];
    int64_t utc;
    if (s_page == PAGE_ZONES && s_list && clock_utc_us(&utc) && (int)(utc / 60000000) != s_zones_min) {
        s_zones_min = (int)(utc / 60000000);                    /* the times in the list move on */
        int n;
        const tz_zone_t *z = tz_region(s_region, &n);
        for (int i = 0; i < n; i++) {                           /* the zones are the first rows, in order */
            zone_line(&z[i], buf, sizeof(buf));
            lv_label_set_text(lv_obj_get_child(lv_obj_get_child(s_list, i), 1), buf);
        }
    }
    if (s_time_info) {
        time_details(buf, sizeof(buf));
        lv_label_set_text(s_time_info, buf);
    }
    if (s_wifi_info) {
        wifi_details(buf, sizeof(buf));
        lv_label_set_text(s_wifi_info, buf);
    }
    if (s_wifi_sub) {
        uint32_t c;
        wifi_summary(buf, sizeof(buf), &c);
        lv_label_set_text(s_wifi_sub, buf);
        lv_obj_set_style_text_color(s_wifi_sub, lv_color_hex(c), 0);
    }
}

/* ---------------------------------------------------------------- widgets */

static lv_obj_t *label(lv_obj_t *parent, const char *txt, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, txt);
    return l;
}

static void set_status(const char *txt)
{
    if (s_status) {
        lv_label_set_text(s_status, txt);
    }
}

static lv_obj_t *button(lv_obj_t *parent, int h, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, lv_pct(100), h);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_ITEM), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_ITEM_PR), LV_STATE_FOCUSED);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_ITEM_PR), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(b, lv_color_hex(COL_BRASS), 0);
    lv_obj_set_style_border_width(b, 3, 0);             /* always there, so the text stays put when highlighted */
    lv_obj_set_style_border_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, LV_STATE_FOCUSED);
    lv_obj_set_style_pad_hor(b, 19, 0);
    /* apply_focus() alone moves the highlight: a touch that only scrolls must not light a second item. */
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLL_ON_FOCUS | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    }
    return b;
}

static lv_obj_t *item(lv_obj_t *parent, const char *txt, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = button(parent, 58, cb, user);
    lv_obj_t *l = label(b, txt, &lv_font_montserrat_28, COL_TEXT);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(l, lv_pct(100));
    lv_obj_center(l);
    return b;
}

/* Two-line item: title plus a smaller coloured line; returns the second label. */
static lv_obj_t *item2(lv_obj_t *parent, const char *title, const char *sub, uint32_t sub_color,
                       lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = button(parent, 74, cb, user);
    lv_obj_t *t = label(b, title, &lv_font_montserrat_28, COL_TEXT);
    lv_obj_set_width(t, lv_pct(100));
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_t *s = label(b, sub, &lv_font_montserrat_16, sub_color);
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s, lv_pct(100));
    lv_obj_align(s, LV_ALIGN_BOTTOM_MID, 0, -8);
    return s;
}

static void item_on_off(lv_obj_t *parent, const char *title, bool on, lv_event_cb_t cb)
{
    item2(parent, title, on ? "On" : "Off", COL_DIM, cb, NULL);
}

/* Title at the top, scrolling column in the middle, status line under it. */
static void frame(const char *title)
{
    /* The status line gets two lines of text at the bottom; the list ends above it. */
    const int list_y = 88, status_y = lv_display_get_vertical_resolution(NULL) - 70;

    lv_obj_clean(s_panel);
    s_status = NULL;
    s_list = NULL;
    s_wifi_info = NULL;
    s_wifi_sub = NULL;
    s_time_info = NULL;                 /* else refresh_cb writes into a deleted label (0.16.5 crash) */

    lv_obj_t *t = label(s_panel, title, &lv_font_montserrat_28, COL_BRASS);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(t, 300);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 44);

    s_list = lv_obj_create(s_panel);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 320, status_y - 6 - list_y);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, list_y);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_list, 10, 0);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);

    s_status = label(s_panel, s_note[0] ? s_note : HINT, &lv_font_montserrat_16, COL_DIM);
    s_note[0] = '\0';
    lv_obj_set_width(s_status, 260);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, status_y);
}

/* ---------------------------------------------------------------- highlight */

static lv_obj_t *nth_button(int n, int *count)
{
    lv_obj_t *found = NULL;
    int k = 0;
    uint32_t total = s_list ? lv_obj_get_child_count(s_list) : 0;
    for (uint32_t i = 0; i < total; i++) {
        lv_obj_t *c = lv_obj_get_child(s_list, (int32_t)i);
        if (!lv_obj_check_type(c, &lv_button_class)) {
            continue;
        }
        if (k == n) {
            found = c;
        }
        k++;
    }
    if (count) {
        *count = k;
    }
    return found;
}

/* Highlight button s_focus (clamped) and scroll it into view. */
static void apply_focus(void)
{
    int count = 0;
    nth_button(0, &count);
    if (count == 0) {
        return;
    }
    if (s_focus >= count) {
        s_focus = count - 1;
    }
    for (int i = 0; i < count; i++) {
        lv_obj_t *b = nth_button(i, NULL);
        if (i == s_focus) {
            lv_obj_add_state(b, LV_STATE_FOCUSED);
            if (i == 0) {
                lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);     /* show the text above the first item */
            }
            lv_obj_scroll_to_view(b, LV_ANIM_OFF);
        } else {
            lv_obj_remove_state(b, LV_STATE_FOCUSED);
        }
    }
}

/* ---------------------------------------------------------------- worker */

static void post_job(job_type_t type)
{
    job_t j = {.type = type};
    s_busy = true;
    if (xQueueSend(s_jobs, &j, 0) != pdTRUE) {
        s_busy = false;
        set_status("Busy, try again");
    }
}

static void apply_result(void *arg)                     /* LVGL thread */
{
    job_result_t *r = arg;
    s_busy = false;
    if (!s_panel) {
        free(r);
        return;
    }
    set_status(net_result_text(r->result));
    refresh_cb(NULL);
    free(r);
}

static void worker(void *arg)
{
    job_t j;
    while (1) {
        if (xQueueReceive(s_jobs, &j, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        job_result_t *r = calloc(1, sizeof(*r));
        if (!r) {
            s_busy = false;
            continue;
        }
        r->type = j.type;
        r->result = net_sync_time();
        ESP_LOGI(TAG, "job %d done", j.type);
        if (bsp_display_lock(2000) == ESP_OK) {
            lv_async_call(apply_result, r);
            bsp_display_unlock();
        } else {
            s_busy = false;
            free(r);
        }
    }
}

/* ---------------------------------------------------------------- callbacks */

static void on_close(lv_event_t *e)
{
    (void)e;
    if (s_panel) {
        lv_obj_delete_async(s_panel);
        forget_panel();
    }
}

static void on_to_main(lv_event_t *e)     { (void)e; go(PAGE_MAIN); }
static void on_to_faces(lv_event_t *e)    { (void)e; go(PAGE_FACES); }
static void on_to_wifi(lv_event_t *e)     { (void)e; go(PAGE_WIFI); }
static void on_to_display(lv_event_t *e)  { (void)e; go(PAGE_DISPLAY); }
static void on_to_system(lv_event_t *e)   { (void)e; s_reset_armed = s_off_armed = false; go(PAGE_SYSTEM); }
static void on_to_time(lv_event_t *e)     { (void)e; go(PAGE_TIME); }

static void on_to_settime(lv_event_t *e)  { (void)e; go(PAGE_SETTIME); }
static void on_to_regions(lv_event_t *e)  { (void)e; go(PAGE_REGIONS); }

/* user data: region number */
static void on_region(lv_event_t *e)
{
    s_region = (int)(intptr_t)lv_event_get_user_data(e);
    go(PAGE_ZONES);
}

/* user data: the zone */
static void on_zone(lv_event_t *e)
{
    clock_set_zone(lv_event_get_user_data(e));
    char txt[48];
    zone_text(txt, sizeof(txt));
    snprintf(s_note, sizeof(s_note), "Time zone: %s", txt);
    go(PAGE_TIME);
}

static void on_auto_sync(lv_event_t *e)
{
    (void)e;
    settings_set_int("auto_sync", !settings_get_int("auto_sync", CLOCK_AUTO_SYNC_DEFAULT));
    go(PAGE_TIME);
}

static void on_auto_cal(lv_event_t *e)
{
    (void)e;
    settings_set_int("auto_cal", !settings_get_int("auto_cal", CLOCK_AUTO_CAL_DEFAULT));
    go(PAGE_TIME);
}

static void on_cal_reset(lv_event_t *e)
{
    (void)e;
    clock_cal_reset();
    snprintf(s_note, sizeof(s_note), "%s", pcf_present() ? "RTC trim back to 0" : "Calibration back to the default");
    go(PAGE_TIME);
}

/* user data: shift in minutes */
static void on_shift(lv_event_t *e)
{
    int minutes = (int)(intptr_t)lv_event_get_user_data(e);
    clock_manual_shift((int64_t)minutes * 60 * 1000000);
    set_status(minutes % 60 == 0 ? "Hour changed" : "Minute changed");
}

/* The hands stay where they are, also when the clocks change between the two dates. */
static void shift_days(int days)
{
    int64_t d = days * 86400LL, utc;
    if (clock_utc_us(&utc)) {
        int64_t s = utc / 1000000;
        d -= (tz_offset_min(clock_zone(), s + d) - tz_offset_min(clock_zone(), s)) * 60;
    }
    clock_manual_shift(d * 1000000);
}

/* user data: +1 or -1 */
static void on_day(lv_event_t *e)
{
    shift_days((int)(intptr_t)lv_event_get_user_data(e));
    set_status("Day changed");
}

/* user data: +1 or -1. The same day of that month, or its last one. A watch that is not set starts with the day
 * this version was built, which may be long ago: that is what the months are for. */
static void on_month(lv_event_t *e)
{
    int days = 0;
    struct tm t;
    if (clock_local(&t)) {
        int m = t.tm_year * 12 + t.tm_mon + (int)(intptr_t)lv_event_get_user_data(e);
        int64_t first = tz_days(1900 + m / 12, m % 12 + 1, 1);
        int len = (int)(tz_days(1900 + (m + 1) / 12, (m + 1) % 12 + 1, 1) - first);
        days = (int)(first + (t.tm_mday < len ? t.tm_mday : len) - tz_days(1900 + t.tm_year, t.tm_mon + 1, 1) - t.tm_mday);
    }
    shift_days(days);
    set_status("Month changed");
}

static void on_zero(lv_event_t *e)
{
    (void)e;
    if (clock_quality() == CLOCK_UNSET) {
        set_status("Set the hour and the date first");
        return;
    }
    clock_manual_zero_seconds();
    set_status("Seconds set to :00");
}

/* Favorite faces page, status line: what PWR does on the watch face now. */
static void favorites_status(void)
{
    char txt[64];
    int n = faces_favorite_count();
    if (n == 0) {
        snprintf(txt, sizeof(txt), "No favorites: PWR shows all %d", faces_count());
    } else if (n == 1) {
        snprintf(txt, sizeof(txt), "1 favorite: PWR stays on it");
    } else {
        snprintf(txt, sizeof(txt), "%d favorites: PWR shows these", n);
    }
    set_status(txt);
}

/* user data: face number. The row is updated in place, so the list keeps its scroll position. */
static void on_favorite(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    faces_toggle_favorite(i);
    lv_obj_invalidate(lv_event_get_current_target_obj(e));      /* redraws its star */
    favorites_status();
    s_focus = i;                                                /* the rows are the first buttons, in face order */
    apply_focus();
}

static void on_restart(lv_event_t *e)
{
    (void)e;
    ESP_LOGW(TAG, "restart from Settings");
    bsp_display_brightness_set(0);
    esp_restart();
}

static void on_dump(lv_event_t *e)
{
    (void)e;
    set_status("Sending battery log over USB...");
    battlog_dump();
    set_status("Battery log sent (lines start with BATTLOG)");
}

static void on_power_off(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_current_target_obj(e);
    if (!s_off_armed) {
        s_off_armed = true;
        lv_obj_t *l = lv_obj_get_child(btn, 0);
        if (l) {
            lv_label_set_text(l, "Select again");
        }
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x5A2A1E), 0);
        set_status("Powers off. PWR turns the watch on again");
        return;
    }
    s_off_armed = false;
    controller_request_power_off();                     /* carried out outside the display lock */
}

static void on_factory_reset(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_current_target_obj(e);
    if (!s_reset_armed) {
        s_reset_armed = true;
        lv_obj_t *l = lv_obj_get_child(btn, 0);
        if (l) {
            lv_label_set_text(l, "Select again");
        }
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x5A2A1E), 0);
        set_status("Erases Wi-Fi, all settings and favorites, then restarts");
        return;
    }
    bsp_display_brightness_set(0);
    settings_factory_reset();
}

static void on_sync(lv_event_t *e)
{
    (void)e;
    if (s_busy) {
        return;
    }
    set_status("Syncing time...");
    post_job(JOB_SYNC);
}

static void on_open_wifi(lv_event_t *e)
{
    (void)e;
    settings_set_int("open_wifi", !settings_get_int("open_wifi", 1));
    go(PAGE_WIFI);
}

static void on_forget(lv_event_t *e)
{
    (void)e;
    net_forget();
    snprintf(s_note, sizeof(s_note), "Saved network removed");
    go(PAGE_WIFI);
}

static void on_brightness(lv_event_t *e)
{
    (void)e;
    int cur = settings_get_int("bright", CONFIG_WATCH_BRIGHTNESS);
    int i = 0;
    while (i < BRIGHT_COUNT && BRIGHT_CHOICES[i] <= cur) {      /* next step above the current value */
        i++;
    }
    int v = BRIGHT_CHOICES[i % BRIGHT_COUNT];
    settings_set_int("bright", v);
    bsp_display_brightness_set(v);
    go(PAGE_DISPLAY);
}

static void on_batt_ring(lv_event_t *e)
{
    (void)e;
    settings_set_int("batt_ring", !settings_get_int("batt_ring", 1));
    faces_battery_ring_changed_nolock();
    go(PAGE_DISPLAY);
}

static void on_chg_on(lv_event_t *e)
{
    (void)e;
    settings_set_int("chg_on", !settings_get_int("chg_on", 1));
    go(PAGE_DISPLAY);
}

static void on_awake(lv_event_t *e)
{
    (void)e;
    int cur = settings_get_int("awake_s", CONFIG_WATCH_AWAKE_MS / 1000);
    int i = 0;
    while (i < AWAKE_COUNT && AWAKE_CHOICES[i] != cur) {
        i++;
    }
    settings_set_int("awake_s", AWAKE_CHOICES[(i + 1) % AWAKE_COUNT]);
    go(PAGE_DISPLAY);
}

/* ---------------------------------------------------------------- pages */

static void build_main(void)
{
    frame("Settings");
    char sum[64], txt[48];
    uint32_t c;
    int fav = faces_favorite_count();
    if (fav) {
        snprintf(txt, sizeof(txt), "%d saved", fav);
    } else {
        snprintf(txt, sizeof(txt), "None saved");
    }
    item2(s_list, "Favorite faces", txt, COL_DIM, on_to_faces, NULL);
    wifi_summary(sum, sizeof(sum), &c);
    s_wifi_sub = item2(s_list, "Wi-Fi", sum, c, on_to_wifi, NULL);
    snprintf(txt, sizeof(txt), "Brightness %d%%", settings_get_int("bright", CONFIG_WATCH_BRIGHTNESS));
    {
        char tsum[64];
        bool known;
        int64_t unc = clock_uncertainty_us(&known);
        clock_quality_t q = clock_quality();
        if (q == CLOCK_UNSET) {
            snprintf(tsum, sizeof(tsum), "%s, not set", clock_zone()->name);
        } else if (!known) {
            snprintf(tsum, sizeof(tsum), "%s, may be off", clock_zone()->name);
        } else {
            snprintf(tsum, sizeof(tsum), "%s, within %.1f s", clock_zone()->name, unc / 1e6);
        }
        item2(s_list, "Time", tsum, q == CLOCK_UNSET || clock_degraded() ? COL_BAD : COL_DIM, on_to_time, NULL);
    }
    item2(s_list, "Display", txt, COL_DIM, on_to_display, NULL);
    snprintf(txt, sizeof(txt), "v%s", WATCH_VERSION);
    item2(s_list, "System", txt, COL_DIM, on_to_system, NULL);
    item(s_list, "Close", on_close, NULL);
}

#define STAR_D  30                                      /* star box; it and the text sit a little left of the */
#define STAR_X  (-3)                                    /* other items' text so "Railroad 24 night" fits */
#define TITLE_X (STAR_X + STAR_D + 8)

/* Star, filled for a favorite and outlined otherwise. user data: face number. */
static void star_draw_cb(lv_event_t *e)
{
    bool on = faces_is_favorite((int)(intptr_t)lv_event_get_user_data(e));
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_current_target_obj(e), &a);
    float cx = (a.x1 + a.x2) / 2.0f, r = STAR_D / 2.0f - 2, cy = (a.y1 + a.y2) / 2.0f + r * 0.05f;
    lv_point_precise_t p[10];                                   /* even: points of the star, odd: notches */
    for (int k = 0; k < 10; k++) {
        float t = k * (float)M_PI / 5.0f, q = k % 2 ? r * 0.45f : r;
        p[k].x = (lv_value_precise_t)lroundf(cx + q * sinf(t));
        p[k].y = (lv_value_precise_t)lroundf(cy - q * cosf(t));
    }
    if (on) {
        lv_draw_triangle_dsc_t d;
        lv_draw_triangle_dsc_init(&d);
        d.color = lv_color_hex(COL_BRASS);
        d.opa = LV_OPA_COVER;
        for (int k = 0; k < 10; k += 2) {                       /* point to the two far notches: these overlap, */
            d.p[0] = p[k];                                      /* so no seams show between them */
            d.p[1] = p[(k + 3) % 10];
            d.p[2] = p[(k + 7) % 10];
            lv_draw_triangle(layer, &d);
        }
    }
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = lv_color_hex(on ? COL_BRASS : COL_DIM);
    l.width = 2;
    l.round_start = l.round_end = 1;
    for (int k = 0; k < 10; k++) {
        l.p1 = p[k];
        l.p2 = p[(k + 1) % 10];
        lv_draw_line(layer, &l);
    }
}

static void build_faces(void)
{
    frame("Favorite faces");
    s_focus = faces_current();                                  /* start on the face the watch is showing */
    for (int i = 0; i < faces_count(); i++) {
        bool now = i == faces_current();
        lv_obj_t *b = button(s_list, now ? 74 : 58, on_favorite, (void *)(intptr_t)i);
        lv_obj_t *star = lv_obj_create(b);
        lv_obj_remove_style_all(star);
        lv_obj_remove_flag(star, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(star, STAR_D, STAR_D);
        lv_obj_align(star, LV_ALIGN_LEFT_MID, STAR_X, 0);
        lv_obj_add_event_cb(star, star_draw_cb, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)i);
        lv_obj_t *t = label(b, faces_title(i), &lv_font_montserrat_28, COL_TEXT);
        lv_obj_align(t, now ? LV_ALIGN_TOP_LEFT : LV_ALIGN_LEFT_MID, TITLE_X, now ? 8 : 0);
        if (now) {
            lv_obj_t *s = label(b, "Showing now", &lv_font_montserrat_16, COL_DIM);
            lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, TITLE_X, -8);
        }
    }
    item(s_list, "Back", on_to_main, NULL);
    favorites_status();
}

static void build_wifi(void)
{
    bool note = s_note[0] != '\0';
    frame("Wi-Fi");
    char buf[200];
    wifi_details(buf, sizeof(buf));
    s_wifi_info = label(s_list, buf, &lv_font_montserrat_16, COL_TEXT);
    lv_obj_set_width(s_wifi_info, lv_pct(100));
    lv_label_set_long_mode(s_wifi_info, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_ver(s_wifi_info, 4, 0);

    item(s_list, "Set time now", on_sync, NULL);
    item_on_off(s_list, "Use open Wi-Fi", settings_get_int("open_wifi", 1), on_open_wifi);
    char ssid[33];
    if (settings_get_str("ssid", ssid, sizeof(ssid))) {
        item(s_list, "Forget network", on_forget, NULL);
    }
    item(s_list, "Back", on_to_main, NULL);
    if (!note && !settings_get_str("ssid", ssid, sizeof(ssid))) {
        set_status("Save a network from the install web page (USB)");
    }
}

static void build_time(void)
{
    bool note = s_note[0] != '\0';
    frame("Time");
    char buf[400];
    clock_summary(buf, sizeof(buf));
    s_time_info = label(s_list, buf, &lv_font_montserrat_16, COL_TEXT);
    lv_obj_set_width(s_time_info, lv_pct(100));
    lv_label_set_long_mode(s_time_info, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_ver(s_time_info, 4, 0);
    item(s_list, "Sync now", on_sync, NULL);
    char txt[48];
    zone_text(txt, sizeof(txt));
    item2(s_list, "Time zone", txt, COL_DIM, on_to_regions, NULL);
    item(s_list, "Set by hand", on_to_settime, NULL);
    item_on_off(s_list, "Auto sync", settings_get_int("auto_sync", CLOCK_AUTO_SYNC_DEFAULT), on_auto_sync);
    /* 1.75C: the sleep-clock calibration; RTC boards: the RTC trim (0.18) */
    item_on_off(s_list, "Auto-calibrate", settings_get_int("auto_cal", CLOCK_AUTO_CAL_DEFAULT), on_auto_cal);
    item(s_list, "Reset calibration", on_cal_reset, NULL);
    item(s_list, "Back", on_to_main, NULL);
    if (!note) {
        set_status(clock_auto_sync_hours() == 24 ? "Auto sync: once a day, saved network"
                                                 : "Auto sync: every 6 hours, saved network");
    }
}

static void build_settime(void)
{
    frame("Set by hand");
    char buf[64];
    time_details(buf, sizeof(buf));
    s_time_info = label(s_list, buf, &lv_font_montserrat_28, COL_BRASS);
    lv_obj_set_width(s_time_info, lv_pct(100));
    static const struct { const char *t; lv_event_cb_t cb; int n; } k[] = {
        {"+1 hour", on_shift, 60}, {"-1 hour", on_shift, -60}, {"+1 minute", on_shift, 1}, {"-1 minute", on_shift, -1},
        {"Seconds :00 now", on_zero, 0},
        {"+1 day", on_day, 1}, {"-1 day", on_day, -1}, {"+1 month", on_month, 1}, {"-1 month", on_month, -1},
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        item(s_list, k[i].t, k[i].cb, (void *)(intptr_t)k[i].n);
    }
    item(s_list, "Back", on_to_time, NULL);
    set_status("Select \"Seconds :00 now\" as a reference clock shows :00");
}

static void build_regions(void)
{
    frame("Time zone");
    s_focus = clock_zone()->region;                             /* start where the watch is */
    for (int r = 0; r < tz_region_count(); r++) {
        if (r == clock_zone()->region) {
            char txt[48];
            zone_text(txt, sizeof(txt));
            item2(s_list, tz_region_name(r), txt, COL_BRASS, on_region, (void *)(intptr_t)r);
        } else {
            item(s_list, tz_region_name(r), on_region, (void *)(intptr_t)r);
        }
    }
    item(s_list, "Back", on_to_time, NULL);
}

static void build_zones(void)
{
    frame(tz_region_name(s_region));
    int64_t utc;
    s_zones_min = clock_utc_us(&utc) ? (int)(utc / 60000000) : 0;
    int n;
    const tz_zone_t *z = tz_region(s_region, &n);
    for (int i = 0; i < n; i++) {
        char txt[64];
        zone_line(&z[i], txt, sizeof(txt));
        bool now = &z[i] == clock_zone();
        if (now) {
            s_focus = i;
        }
        item2(s_list, z[i].name, txt, now ? COL_BRASS : COL_DIM, on_zone, (void *)&z[i]);
    }
    item(s_list, "Back", on_to_regions, NULL);
    set_status("Pick the one with your time");
}

static void build_display(void)
{
    frame("Display");
    char txt[32];
    snprintf(txt, sizeof(txt), "%d%%", settings_get_int("bright", CONFIG_WATCH_BRIGHTNESS));
    item2(s_list, "Brightness", txt, COL_DIM, on_brightness, NULL);
    int awake = settings_get_int("awake_s", CONFIG_WATCH_AWAKE_MS / 1000);
    if (awake > 0) {
        snprintf(txt, sizeof(txt), "%d s", awake);
    } else {
        snprintf(txt, sizeof(txt), "Always");
    }
    item2(s_list, "Screen on", txt, COL_DIM, on_awake, NULL);
    item_on_off(s_list, "On while charging", settings_get_int("chg_on", 1), on_chg_on);
    item_on_off(s_list, "Battery indicator", settings_get_int("batt_ring", 1), on_batt_ring);
    item(s_list, "Back", on_to_main, NULL);
}

static void build_system(void)
{
    frame("System");
    static char buf[1024];                      /* LVGL task only */
    int o = snprintf(buf, sizeof(buf), "%s %s (%s)\n", WATCH_NAME, WATCH_VERSION, BOARD_SHORT);
    battlog_summary(buf + o, sizeof(buf) - o);
    o = (int)strlen(buf);
    if (o < (int)sizeof(buf) - 2) {
        buf[o++] = '\n';
        lowpower_summary(buf + o, sizeof(buf) - o);
        o = (int)strlen(buf);
    }
    if (o < (int)sizeof(buf) - 2) {
        buf[o++] = '\n';
        clock_summary(buf + o, sizeof(buf) - o);
    }
    lv_obj_t *info = label(s_list, buf, &lv_font_montserrat_16, COL_TEXT);
    lv_obj_set_width(info, lv_pct(100));
    lv_label_set_long_mode(info, LV_LABEL_LONG_MODE_WRAP);
    item(s_list, "Send log over USB", on_dump, NULL);
    item(s_list, "Power off", on_power_off, NULL);
    item(s_list, "Restart", on_restart, NULL);
    item(s_list, "Factory reset", on_factory_reset, NULL);
    item(s_list, "Back", on_to_main, NULL);
}

static void build_cb(void *arg)
{
    if (!s_panel) {
        return;
    }
    page_t page = (page_t)(intptr_t)arg;
    if (page != s_page) {
        s_focus = 0;                                    /* same page rebuilt: keep the highlight */
    }
    s_page = page;
    switch (s_page) {
    case PAGE_MAIN:     build_main(); break;
    case PAGE_FACES:    build_faces(); break;
    case PAGE_WIFI:     build_wifi(); break;
    case PAGE_DISPLAY:  build_display(); break;
    case PAGE_SYSTEM:   build_system(); break;
    case PAGE_TIME:     build_time(); break;
    case PAGE_SETTIME:  build_settime(); break;
    case PAGE_REGIONS:  build_regions(); break;
    case PAGE_ZONES:    build_zones(); break;
    }
    apply_focus();
}

static void go(page_t page)
{
    lv_async_call(build_cb, (void *)(intptr_t)page);
}

/* ---------------------------------------------------------------- public */

void settings_ui_init(void)
{
    s_jobs = xQueueCreate(2, sizeof(job_t));
    xTaskCreate(worker, "settings_net", 8192, NULL, 3, NULL);
}

void settings_ui_open_nolock(void)
{
    if (s_panel) {
        return;
    }
    s_panel = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_panel);
    lv_obj_set_size(s_panel, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(COL_BG), 0);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_foreground(s_panel);
    s_note[0] = '\0';
    s_page = PAGE_MAIN;
    s_focus = 0;
    build_main();
    apply_focus();
    touch_set_active(true);                         /* the menu is the only place with touch */
    s_refresh = lv_timer_create(refresh_cb, 1000, NULL);
}

void settings_ui_toggle(void)
{
    if (bsp_display_lock(1000) != ESP_OK) {
        return;
    }
    if (s_panel) {
        lv_obj_delete(s_panel);
        forget_panel();
    } else {
        settings_ui_open_nolock();
    }
    bsp_display_unlock();
}

void settings_ui_close(void)
{
    if (!s_panel || bsp_display_lock(1000) != ESP_OK) {
        return;
    }
    if (s_panel) {
        lv_obj_delete(s_panel);
        forget_panel();
    }
    bsp_display_unlock();
}

void settings_ui_next(void)
{
    if (!s_panel || bsp_display_lock(1000) != ESP_OK) {
        return;
    }
    int count = 0;
    nth_button(0, &count);
    if (s_panel && count > 0) {
        s_focus = (s_focus + 1) % count;
        apply_focus();
    }
    bsp_display_unlock();
}

void settings_ui_select(void)
{
    if (!s_panel || bsp_display_lock(1000) != ESP_OK) {
        return;
    }
    lv_obj_t *b = s_panel ? nth_button(s_focus, NULL) : NULL;
    if (b) {
        lv_obj_send_event(b, LV_EVENT_CLICKED, NULL);
    }
    bsp_display_unlock();
}

bool settings_ui_is_open(void) { return s_panel != NULL; }
bool settings_ui_busy(void)    { return s_busy; }
