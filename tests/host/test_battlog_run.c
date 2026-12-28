/* The discharge run of the System page ("This run", "Last run"). */
#include "battlog_run.h"

#include <stdio.h>
#include <string.h>

static int fails, checks;
#define CHECK(c)                                                 \
    do {                                                         \
        checks++;                                                \
        if (!(c)) {                                              \
            fails++;                                             \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                        \
    } while (0)

#define T0 1797894408u
static runs_t t;

static void rec(uint32_t epoch, uint32_t up, int boot, int mv, bool usb, int why, int reset)
{
    rec_t r = {.epoch = epoch, .uptime_s = up, .boot = (uint16_t)boot, .mv = (uint16_t)mv,
               .flags = usb ? FLAG_USB : 0, .why = (uint8_t)why, .reset = (uint8_t)reset};
    runs_add(&t, &r);
}

/* 15-minute records of a sleeping watch: the uptime counts 900 s while 906 pass. */
static uint32_t sleep_run(uint32_t epoch, uint32_t *up, int boot, int n, int mv)
{
    for (int i = 0; i < n; i++) {
        epoch += 906;
        *up += 900;
        rec(epoch, *up, boot, mv - i / 4, false, WHY_SLEEP, 0);
    }
    return epoch;
}

int main(void)
{
    /* The 2.06 of Dec 21-27: runs flat, is tried twice with PWR, then charged. It said 146.3 h; it ran 131.2. */
    uint32_t up = 3601, e = T0;
    rec(T0 - 900, 2700, 45, 4150, true, WHY_AWAKE, 0);
    rec(T0, 3601, 45, 4144, false, WHY_SLEEP, 0);
    e = sleep_run(e, &up, 45, 521, 4140);
    rec(e, up, 45, 3348, false, WHY_EMPTY, 0);
    uint32_t want = e - T0;
    CHECK(!t.in_run && t.have_done && t.flat && t.done.on_s == want);
    rec(e + 32170, 1, 46, 3356, false, WHY_BOOT, RESET_POWERON);
    rec(e + 32170, 1, 46, 3356, false, WHY_EMPTY, 0);
    rec(e + 54417, 1, 47, 3359, false, WHY_BOOT, RESET_POWERON);
    rec(e + 54417, 2, 47, 3359, false, WHY_EMPTY, 0);
    CHECK(!t.in_run && t.done.on_s == want && t.done.last.mv == 3348 && t.done.start.mv == 4144);
    rec(e + 54565, 1, 48, 3461, true, WHY_BOOT, RESET_POWERON);
    CHECK(!t.in_run && !t.flat && t.done.on_s == want);

    /* Switched off for a day in the middle: only the hours switched on count. */
    memset(&t, 0, sizeof(t));
    up = 0;
    rec(T0, 0, 1, 4150, false, WHY_BOOT, RESET_POWERON);
    e = sleep_run(T0, &up, 1, 40, 4140);
    rec(e, up, 1, 4100, false, WHY_OFF, 0);
    rec(e + 86400, 0, 2, 4098, false, WHY_BOOT, RESET_POWERON);
    up = 0;
    e = sleep_run(e + 86400, &up, 2, 40, 4090);
    CHECK(t.in_run && !t.have_done && t.run.on_s == 80 * 906);
    /* a restart (software, USB console, watchdog) goes on counting */
    rec(e + 300, 0, 3, 4080, false, WHY_BOOT, 3);
    CHECK(t.run.on_s == 80 * 906 + 300);

    /* The cable in and out for a moment does not replace the last run. */
    rec(e + 400, 100, 3, 4180, true, WHY_AWAKE, 0);
    CHECK(!t.in_run && t.done.on_s == 80 * 906 + 300);
    rec(e + 500, 200, 3, 4150, false, WHY_AWAKE, 0);
    rec(e + 800, 500, 3, 4149, false, WHY_AWAKE, 0);
    CHECK(t.in_run && t.run.on_s == 300);
    rec(e + 900, 600, 3, 4180, true, WHY_AWAKE, 0);
    CHECK(!t.in_run && t.done.on_s == 80 * 906 + 300);

    /* Clock not set, then set, then put forward a day by hand: the uptime counts. */
    memset(&t, 0, sizeof(t));
    rec(0, 0, 7, 4150, false, WHY_BOOT, RESET_POWERON);
    rec(0, 900, 7, 4149, false, WHY_SLEEP, 0);
    rec(T0, 1800, 7, 4148, false, WHY_SLEEP, 0);
    rec(T0 + 87306, 2700, 7, 4147, false, WHY_SLEEP, 0);
    rec(T0 + 87306 + 906, 3600, 7, 4146, false, WHY_SLEEP, 0);
    CHECK(t.run.on_s == 900 + 900 + 900 + 906);
    /* ... and back: a clock that steps backwards is no use either */
    rec(T0, 4500, 7, 4145, false, WHY_SLEEP, 0);
    CHECK(t.run.on_s == 900 + 900 + 900 + 906 + 900);

    /* Another battery put in after an empty one, no USB in between. */
    memset(&t, 0, sizeof(t));
    up = 0;
    rec(T0, 0, 1, 3700, false, WHY_BOOT, RESET_POWERON);
    e = sleep_run(T0, &up, 1, 10, 3600);
    rec(e, up, 1, 3340, false, WHY_EMPTY, 0);
    rec(0, 0, 2, 4160, false, WHY_BOOT, RESET_POWERON);
    CHECK(!t.in_run);
    rec(0, 900, 2, 4158, false, WHY_SLEEP, 0);
    rec(0, 1800, 2, 4157, false, WHY_SLEEP, 0);
    CHECK(t.in_run && t.run.on_s == 900 && t.run.start.mv == 4158 && t.done.last.mv == 3340);

    /* No battery reading (0 mV) and an empty log. */
    memset(&t, 0, sizeof(t));
    rec(T0, 0, 1, 0, false, WHY_BOOT, RESET_POWERON);
    rec(T0, 0, 1, 0, false, WHY_EMPTY, 0);
    CHECK(!t.in_run && !t.have_done);

    printf("battery runs: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
