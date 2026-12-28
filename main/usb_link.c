#include "usb_link.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include "axp.h"
#include "buttons.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_private/periph_ctrl.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "evlog.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "nvs.h"
#include "soc/gpio_periph.h"
#include "soc/io_mux_reg.h"
#include "soc/usb_pins.h"
#include "usb_link_pulls.h"
#include "usb_link_step.h"

static const char *TAG = "usb";

#define PIN_DP  ((gpio_num_t)USBPHY_DP_NUM)

static ul_t s_link;
static uint32_t s_conf0_boot;               /* the pull bits as this start found them */
static uint32_t s_pin_boot;                 /* D+ in the pin table: its input buffer goes back to that after a sleep */
static uint32_t s_resets;                   /* bus resets seen since the cable went in: a computer is trying */

/* ---------------------------------------------------------------- the last cables (NVS "usb") */

enum { RES_OPEN, RES_COMPUTER, RES_NONE, RES_UNPLUGGED };   /* open: the power was cut or the watch restarted first */

typedef struct {
    uint32_t utc, uptime_s;
    uint32_t conf0;                         /* when the cable was noticed */
    uint32_t raw, ep0;                      /* at the result: interrupt bits; how far the computer read endpoint 0 */
    int32_t host_ms;
    uint8_t how, result, tries, resets;
} cable_t;

#define CABLES 16

static struct {
    uint32_t n;                             /* written so far */
    cable_t c[CABLES];
} s_log;
static nvs_handle_t s_nvs;
static bool s_loaded, s_nvs_ok;

static void log_load(void)
{
    if (s_loaded) {
        return;
    }
    s_loaded = true;
    s_nvs_ok = nvs_open("usb", NVS_READWRITE, &s_nvs) == ESP_OK;
    size_t got = sizeof(s_log);
    if (!s_nvs_ok || nvs_get_blob(s_nvs, "cables", &s_log, &got) != ESP_OK || got != sizeof(s_log)) {
        memset(&s_log, 0, sizeof(s_log));
    }
}

static void log_save(void)
{
    if (s_nvs_ok) {
        nvs_set_blob(s_nvs, "cables", &s_log, sizeof(s_log));
        nvs_commit(s_nvs);
    }
}

static const char *how_text(uint8_t how)
{
    static const char *const T[] = {"start", "awake", "pc", "boot", "look"};
    return how < sizeof(T) / sizeof(T[0]) ? T[how] : "?";
}

static void result(uint8_t r)
{
    cable_t *c = &s_log.c[(s_log.n - 1) % CABLES];
    c->result = r;
    c->host_ms = s_link.host_ms;
    c->tries = (uint8_t)s_link.tries;
    c->resets = s_resets > 255 ? 255 : (uint8_t)s_resets;
    c->raw = usb_serial_jtag_ll_get_intraw_mask();
    c->ep0 = USB_SERIAL_JTAG.in_ep0_st.val;
    log_save();
}

/* ---------------------------------------------------------------- the bus */

/* As close to cutting the power as software gets: the USB block starts over, then the driver's interrupts are back. */
static void restart_block(void)
{
    PERIPH_RCC_ATOMIC() {
        usb_serial_jtag_ll_reset_register();
    }
    usb_serial_jtag_ll_phy_enable_external(false);
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT | USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
}

static bool bus_reset_seen(void)
{
    if (!(usb_serial_jtag_ll_get_intraw_mask() & USB_SERIAL_JTAG_INTR_BUS_RESET)) {
        return false;
    }
    usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_BUS_RESET);
    s_resets++;
    return true;
}

static void carry_out(ul_act_t a)
{
    switch (a) {
    case UL_DETACH:
        ESP_LOGI(TAG, "no computer yet: appearing again (%d of %d)", s_link.tries, UL_TRIES);
        usb_pulls_off();
        break;
    case UL_ATTACH_RESTART:
        restart_block();
        usb_pulls_default();
        break;
    case UL_ATTACH:
        usb_pulls_default();
        break;
    case UL_SAY_HOST:
        ESP_LOGI(TAG, "computer connected %ld ms after the cable, tries %d", (long)s_link.host_ms, s_link.tries);
        evlog_add("usb_ok", "", s_link.host_ms, s_link.tries);
        result(RES_COMPUTER);
        break;
    case UL_SAY_NONE:
        ESP_LOGI(TAG, "no computer: a charger, or a computer that is off (%lu bus resets)", (unsigned long)s_resets);
        evlog_add("usb_no", "", s_link.tries, (int32_t)s_resets);
        result(RES_NONE);
        break;
    default:
        break;
    }
}

void usb_link_init(void)
{
    s_conf0_boot = USB_SERIAL_JTAG.conf0.val;
    if (!usb_pulls_ok(s_conf0_boot)) {      /* a restart keeps what an earlier version left */
        ESP_LOGW(TAG, "USB pull-ups were off (0x%08lx): put back", (unsigned long)s_conf0_boot);
        evlog_add("usb_fix", "", (int32_t)s_conf0_boot, 0);
        usb_pulls_default();
    }
    gpio_pullup_en(PIN_DP);                 /* so D+ never floats in sleep */
    s_pin_boot = REG_READ(GPIO_PIN_MUX_REG[PIN_DP]);
}

void usb_link_cable(usb_found_t how)
{
    s_resets = 0;
    uint32_t conf0 = how == USB_AT_START ? s_conf0_boot : USB_SERIAL_JTAG.conf0.val;
    /* Found asleep, and no computer is at it now: whatever it tried got no answer. */
    bool trying = bus_reset_seen() || usb_serial_jtag_is_connected();
    bool missed = (how == USB_BY_LOOK || how == USB_BY_BOOT) && !trying;

    struct timeval tv;
    gettimeofday(&tv, NULL);
    ESP_LOGI(TAG, "cable (%s)", how_text(how));
    evlog_add("usb", how_text(how), axp_battery_mv(), (int32_t)conf0);
    ul_act_t a = ul_start(&s_link, esp_timer_get_time(), missed);
    carry_out(a);                           /* before the flash write below: it takes a while */
    log_load();
    s_log.c[s_log.n++ % CABLES] = (cable_t){
        .utc = tv.tv_sec > 1704067200 ? (uint32_t)tv.tv_sec : 0,
        .uptime_s = (uint32_t)(esp_timer_get_time() / 1000000),
        .conf0 = conf0,
        .host_ms = -1,
        .how = (uint8_t)how,
    };
    log_save();                             /* now: the power may be cut before there is a result */
}

void usb_link_poll(bool usb)
{
    if (!usb) {
        if (s_link.st == UL_IDLE) {
            return;
        }
        bool open = s_link.st == UL_WAIT || s_link.st == UL_OFF;
        carry_out(ul_stop(&s_link));
        evlog_add("usb", "out", axp_battery_mv(), 0);
        if (open) {
            result(RES_UNPLUGGED);
        }
        usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_BUS_RESET);
        return;
    }
    if (s_link.st == UL_IDLE) {             /* nobody announced it */
        usb_link_cable(USB_SCREEN_ON);
    }
    bus_reset_seen();
    carry_out(ul_step(&s_link, esp_timer_get_time(), usb_serial_jtag_is_connected()));
}

/* ---------------------------------------------------------------- woken by a computer */

/* Whatever the pin does, it must never keep the watch from sleeping. Without a computer it could: held low by moisture
 * in the connector every sleep would be refused, static or noise would wake the watch over and over. Then it is no wake
 * source for 10 minutes, twice as long each time in a row; the regular look still finds the cable. */
#define PAUSE_US     (600 * 1000000LL)
#define PAUSE_MAX    7                      /* doublings: 21 h */
#define POWER_WAIT   50                     /* x 20 ms: USB power shows in the PMIC a moment after the data lines */
#define PULSES       6                      /* wake-ups without USB power, in an hour */
#define REFUSED      40                     /* sleeps refused in a row, 50 ms apart; the clock chip takes up to 26 */

static bool s_armed;
static int64_t s_arm_from;
static int64_t s_pulse_t0;
static int s_pulses, s_refused, s_false_run;
static uint32_t s_pc_wakes, s_false_wakes;

static void pause_wake(const char *why)
{
    int n = s_false_run < PAUSE_MAX ? s_false_run : PAUSE_MAX;
    int minutes = (int)((PAUSE_US << n) / 60000000);
    s_false_run++;
    s_pulses = s_refused = 0;
    s_arm_from = esp_timer_get_time() + (PAUSE_US << n);
    ESP_LOGW(TAG, "D+ (%s) without USB power: not a wake source for %d min", why, minutes);
    evlog_add("usb_dp", why, (int32_t)s_false_wakes, minutes);
}

void usb_link_sleep_begin(void)
{
    if (esp_timer_get_time() < s_arm_from) {
        return;
    }
    gpio_ll_input_enable(&GPIO, PIN_DP);    /* only the input buffer: gpio_config() would take the pin from USB */
    gpio_wakeup_enable(PIN_DP, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    s_armed = true;
}

bool usb_link_sleep_end(esp_err_t slept)
{
    if (!s_armed) {
        return false;
    }
    bool low = gpio_ll_get_level(&GPIO, PIN_DP) == 0;
    gpio_wakeup_disable(PIN_DP);
    if (!(s_pin_boot & FUN_IE)) {
        gpio_ll_input_disable(&GPIO, PIN_DP);
    }
    s_armed = false;
    if (buttons_boot_down_raw()) {
        return false;                       /* BOOT did it; the controller looks for the cable itself */
    }
    if (slept != ESP_OK) {                  /* refused: D+ was low already, or the clock chip is busy */
        if (low && axp_vbus_good()) {
            s_pc_wakes++;
            return true;
        }
        if (++s_refused >= REFUSED) {
            s_false_wakes++;
            pause_wake(low ? "low" : "busy");
        }
        return false;
    }
    s_refused = 0;
    if (!(esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_GPIO))) {
        return false;                       /* the timer */
    }
    for (int i = 0; i < POWER_WAIT; i++) {
        if (axp_vbus_good()) {
            s_pc_wakes++;
            s_false_run = s_pulses = 0;
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    int64_t now = esp_timer_get_time();
    s_false_wakes++;
    if (s_pulses == 0 || now - s_pulse_t0 > 3600 * 1000000LL) {
        s_pulse_t0 = now;
        s_pulses = 0;
    }
    if (++s_pulses >= PULSES) {
        pause_wake("pulse");
    }
    return false;
}

/* ---------------------------------------------------------------- log */

void usb_link_dump(void)
{
    static const char *const R[] = {"open", "computer", "none", "unplugged"};
    static const char *const S[] = {"no cable", "waiting", "off the bus", "computer", "no computer"};
    log_load();
    printf("SYSTEM,usb,state=%s,conf0=0x%04lx,conf0_boot=0x%04lx,pin_boot=0x%04lx,pc_wakes=%lu,false_wakes=%lu\n",
           S[s_link.st], (unsigned long)USB_SERIAL_JTAG.conf0.val, (unsigned long)s_conf0_boot,
           (unsigned long)s_pin_boot, (unsigned long)s_pc_wakes, (unsigned long)s_false_wakes);
    printf("USBLOG,n,utc,uptime_s,found,result,computer_ms,tries,bus_resets,conf0,raw,ep0\n");
    uint32_t have = s_log.n < CABLES ? s_log.n : CABLES;
    for (uint32_t i = s_log.n - have; i < s_log.n; i++) {
        const cable_t *c = &s_log.c[i % CABLES];
        printf("USBLOG,%lu,%lu,%lu,%s,%s,%ld,%u,%u,0x%04lx,0x%03lx,0x%04lx\n", (unsigned long)i,
               (unsigned long)c->utc, (unsigned long)c->uptime_s, how_text(c->how), R[c->result & 3], (long)c->host_ms,
               c->tries, c->resets, (unsigned long)c->conf0, (unsigned long)c->raw, (unsigned long)c->ep0);
    }
    printf("USBLOG,end\n");
}
