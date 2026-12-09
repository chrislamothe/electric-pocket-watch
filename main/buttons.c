#include "buttons.h"
#include "evlog.h"

#include "esp_timer.h"

#define DEBOUNCE_SAMPLES 3          /* 3 x 10 ms */
#define LONG_PRESS_MS    800
#define DOUBLE_PRESS_MS  350

static bool s_pwr_pending;           /* one PWR short press seen, waiting for a second */
static int64_t s_pwr_pending_ms;

typedef struct {
    gpio_num_t pin;                 /* GPIO_NUM_NC: read through board_pwr_down() */
    bool active_high;
    bool down;                      /* debounced state */
    int agree;                      /* consecutive samples disagreeing with 'down' */
    int64_t down_at_ms;
    bool long_fired;
    bool consumed;
} button_t;

static button_t s_boot = {.pin = PIN_BOOT, .active_high = false};
static button_t s_pwr  = {.pin = GPIO_NUM_NC, .active_high = true};

static inline int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static bool raw_down(const button_t *b)
{
    if (b->pin == GPIO_NUM_NC) {
        return board_pwr_down();
    }
    return (gpio_get_level(b->pin) != 0) == b->active_high;
}

void buttons_init(void)
{
    gpio_config_t boot = {
        .pin_bit_mask = 1ULL << PIN_BOOT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&boot);
    buttons_sync_and_consume();                 /* PWR is configured by board_init() */
}

bool buttons_boot_down_raw(void) { return raw_down(&s_boot); }
bool buttons_pwr_down_raw(void)  { return raw_down(&s_pwr); }

static void sync_one(button_t *b)
{
    b->down = raw_down(b);
    b->agree = 0;
    b->down_at_ms = now_ms();
    b->long_fired = false;
    b->consumed = b->down;
}

void buttons_sync_and_consume(void)
{
    s_pwr_pending = false;
    sync_one(&s_boot);
    sync_one(&s_pwr);
}

/* Returns SHORT/LONG for this button, or NONE. */
static int step(button_t *b)
{
    bool raw = raw_down(b);
    int64_t t = now_ms();
    if (raw != b->down) {
        if (++b->agree >= DEBOUNCE_SAMPLES) {
            b->agree = 0;
            b->down = raw;
            if (raw) {
                b->down_at_ms = t;
                b->long_fired = false;
                b->consumed = false;
            } else {
                bool short_press = !b->consumed && !b->long_fired;
                evlog_add(short_press ? "btn" : "btn_end", b == &s_pwr ? "PWR" : "BOOT", (int32_t)(t - b->down_at_ms),
                          b->long_fired);
                b->consumed = true;
                return short_press ? 1 : 0;
            }
        }
    } else {
        b->agree = 0;
    }
    if (b->down && !b->consumed && !b->long_fired && (t - b->down_at_ms) >= LONG_PRESS_MS) {
        b->long_fired = true;
        evlog_add("btn_long", b == &s_pwr ? "PWR" : "BOOT", (int32_t)(t - b->down_at_ms), 0);
        return 2;
    }
    return 0;
}

btn_evt_t buttons_poll(void)
{
    /* BOOT has no double press, so its short press is reported at release, without delay. */
    int r = step(&s_boot);
    if (r == 1) {
        return BTN_BOOT_SHORT;
    }
    if (r == 2) {
        return BTN_BOOT_LONG;
    }
    r = step(&s_pwr);
    int64_t t = now_ms();
    if (r == 1) {
        if (s_pwr_pending) {
            s_pwr_pending = false;
            return BTN_PWR_DOUBLE;
        }
        s_pwr_pending = true;
        s_pwr_pending_ms = t;
        return BTN_EVT_NONE;
    }
    if (r == 2) {
        s_pwr_pending = false;
        return BTN_PWR_LONG;
    }
    if (s_pwr_pending && !s_pwr.down && (t - s_pwr_pending_ms) >= DOUBLE_PRESS_MS) {
        s_pwr_pending = false;
        return BTN_PWR_SHORT;
    }
    return BTN_EVT_NONE;
}
