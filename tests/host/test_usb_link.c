/* A computer has to find the watch: the pull resistors (usb_link_pulls.h) and the steps after a cable went in
 * (usb_link_step.h). */
#include "usb_link_pulls.h"
#include "usb_link_step.h"

#include <stdio.h>
#include <stdlib.h>

uint32_t shim_conf0;

static int fails, checks;
#define CHECK(c)                                                 \
    do {                                                         \
        checks++;                                                \
        if (!(c)) {                                              \
            fails++;                                             \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                        \
    } while (0)

#define POLL 200000LL

static void test_pulls(void)
{
    const uint32_t power_on = 0x4200;               /* register description: D+ pull-up and pads on, the rest 0 */
    CHECK(usb_pulls_ok(power_on));

    shim_conf0 = power_on;
    usb_pulls_off();
    CHECK(!usb_pulls_ok(shim_conf0));
    CHECK(!(shim_conf0 & 1u << 9));                 /* D+ no longer pulled up: the computer sees the watch go */
    usb_pulls_default();
    CHECK(shim_conf0 == power_on);                  /* and come back */

    /* What 0.16.3 to 0.19.4 did: the override gone, the D+ pull-up still off, for good. */
    usb_pulls_off();
    usb_serial_jtag_ll_phy_disable_pull_override();
    CHECK(!usb_pulls_ok(shim_conf0));
    usb_pulls_default();                            /* the start of a new version repairs it */
    CHECK(shim_conf0 == power_on);

    for (uint32_t bits = 0; bits < 64; bits++) {    /* from any state of the six bits, others untouched */
        shim_conf0 = 0xA0000085u | (bits & 0x1F) << 8 | (bits >> 5) << 14;
        usb_pulls_default();
        CHECK(usb_pulls_ok(shim_conf0));
        CHECK((shim_conf0 & ~USB_PULLS_MASK) == 0xA0000085u);
    }
}

typedef struct {
    ul_t u;
    int64_t t;
    int off, on, restarts, host, none;              /* what was done and said */
    int64_t t_host, t_none;
} run_t;

static void did(run_t *r, ul_act_t a)
{
    r->off += a == UL_DETACH;
    r->on += a == UL_ATTACH || a == UL_ATTACH_RESTART;
    r->restarts += a == UL_ATTACH_RESTART;
    if (a == UL_SAY_HOST) {
        r->host++;
        r->t_host = r->t;
    }
    if (a == UL_SAY_NONE) {
        r->none++;
        r->t_none = r->t;
    }
    CHECK(r->off - r->on == (r->u.st == UL_OFF));   /* off the bus only while the steps say so */
}

static run_t start(bool missed)
{
    run_t r = {0};
    r.t = 5000000;
    did(&r, ul_start(&r.u, r.t, missed));
    return r;
}

static void poll(run_t *r, int n, bool host)
{
    for (int i = 0; i < n; i++) {
        r->t += POLL;
        did(r, ul_step(&r->u, r->t, host));
    }
}

static void test_steps(void)
{
    /* The computer woke the watch, or it was awake: found without any help. */
    run_t r = start(false);
    CHECK(r.off == 0);
    poll(&r, 1, false);
    poll(&r, UL_HOST_POLLS, true);
    CHECK(r.host == 1 && r.off == 0 && r.u.tries == 0 && r.u.host_ms == 400);
    poll(&r, 100000, false);                        /* the computer sleeps for hours: left alone */
    CHECK(r.off == 0 && r.none == 0 && r.host == 1);

    /* Plugged in while the watch slept: it appears again at once. */
    r = start(true);
    CHECK(r.off == 1 && r.on == 0);
    poll(&r, 1, false);
    CHECK(r.on == 0);                               /* 0.2 s: still gone */
    poll(&r, 1, false);
    CHECK(r.on == 1);                               /* 0.4 s: back */
    poll(&r, 1, false);
    poll(&r, UL_HOST_POLLS, true);
    CHECK(r.host == 1 && r.u.tries == 1 && r.u.host_ms == 800);
    CHECK(r.t_host - 5000000 <= 2000000);

    /* A charger: four times, then never again, and the watch stays visible. */
    r = start(true);
    poll(&r, 100000, false);
    CHECK(r.off == UL_TRIES && r.on == UL_TRIES && r.none == 1 && r.host == 0);
    CHECK(r.restarts == UL_TRIES - UL_RESTART_AT + 1);
    CHECK(r.t_none - 5000000 < 20000000);
    r = start(false);
    poll(&r, 100000, false);
    CHECK(r.off == UL_TRIES && r.on == UL_TRIES && r.none == 1);

    /* The computer is switched on later: found, nothing disturbs it. */
    poll(&r, 5, true);
    CHECK(r.host == 1 && r.u.st == UL_HOST && r.off == UL_TRIES && r.u.host_ms > 1000000);

    /* It begins, fails and gives up: a few frames are not a connection. */
    r = start(false);
    poll(&r, 1, false);
    poll(&r, UL_HOST_POLLS - 1, true);
    CHECK(r.host == 0);
    poll(&r, 20, false);
    CHECK(r.off >= 1);
    poll(&r, 5, true);
    CHECK(r.host == 1);

    /* Pulled out while the watch is off the bus: the next computer must see it. */
    r = start(true);
    did(&r, ul_stop(&r.u));
    CHECK(r.off == 1 && r.on == 1 && r.u.st == UL_IDLE);
    did(&r, ul_stop(&r.u));
    CHECK(r.on == 1);
    did(&r, ul_step(&r.u, r.t + POLL, true));       /* no cable: nothing */
    CHECK(r.host == 0);
}

/* Whatever computers and cables do: never left off the bus, never more than four tries a cable. */
static void test_random(void)
{
    srand(1);
    for (int k = 0; k < 20000; k++) {
        run_t r = start(rand() & 1);
        int p = rand() % 100, n = rand() % 200;
        for (int i = 0; i < n; i++) {
            r.t += 100000 + rand() % 900000;        /* the screen coming on holds the loop up */
            did(&r, ul_step(&r.u, r.t, rand() % 100 < p));
        }
        CHECK(r.off <= UL_TRIES && r.host <= 1 && r.none <= 1);
        did(&r, ul_stop(&r.u));
        CHECK(r.off == r.on);
    }
}

int main(void)
{
    test_pulls();
    test_steps();
    test_random();
    printf("usb_link: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
