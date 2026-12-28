#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * What to do about a USB cable until a computer has found the watch, one step per poll (every 200 ms).
 * Pure, tested on the host: tests/host/test_usb_link.c. usb_link.c carries the steps out.
 *
 * A computer looks for a new device once, when it sees the watch appear on the bus. If nothing answered (the watch
 * was asleep) it gives up until the watch goes away and appears again. So: leave the bus, come back, and see
 * whether a computer talks; a few times, because a charger never does.
 */
#define UL_OFF_US      400000LL     /* gone for that long: every hub notices */
#define UL_ANSWER_US   3000000LL    /* a computer has found the watch by then (0.2 to 0.5 s as a rule) */
#define UL_HOST_POLLS  5            /* its frames seen at so many polls in a row: connected */
#define UL_TRIES       4            /* then it is a charger, or a computer that is off and will look when it starts */
#define UL_RESTART_AT  3            /* from this try on the USB block restarts too: the closest to cutting the power */

typedef enum { UL_IDLE, UL_WAIT, UL_OFF, UL_HOST, UL_NONE } ul_state_t;
typedef enum { UL_NOTHING, UL_DETACH, UL_ATTACH, UL_ATTACH_RESTART, UL_SAY_HOST, UL_SAY_NONE } ul_act_t;

typedef struct {
    ul_state_t st;
    int tries;                      /* times the watch left the bus and came back */
    int seen;                       /* polls in a row with a computer talking */
    int64_t t0, until;
    int32_t host_ms;                /* from the cable to the computer's first frame, -1 = none yet */
} ul_t;

static inline ul_act_t ul_retry(ul_t *u, int64_t now)
{
    u->tries++;
    u->seen = 0;
    u->st = UL_OFF;
    u->until = now + UL_OFF_US;
    return UL_DETACH;
}

/* A cable went in. missed: the watch slept and nothing says that a computer is trying right now, so its attempts
 * may be over: appear again at once instead of waiting for one. */
static inline ul_act_t ul_start(ul_t *u, int64_t now, bool missed)
{
    *u = (ul_t){.st = UL_WAIT, .t0 = now, .until = now + UL_ANSWER_US, .host_ms = -1};
    return missed ? ul_retry(u, now) : UL_NOTHING;
}

/* The cable is out. Never leaves the watch off the bus: the next computer has to see it. */
static inline ul_act_t ul_stop(ul_t *u)
{
    ul_act_t a = u->st == UL_OFF ? UL_ATTACH : UL_NOTHING;
    u->st = UL_IDLE;
    return a;
}

static inline ul_act_t ul_step(ul_t *u, int64_t now, bool host)
{
    if (u->st == UL_OFF) {
        if (now < u->until) {
            return UL_NOTHING;
        }
        u->st = UL_WAIT;
        u->until = now + UL_ANSWER_US;
        return u->tries >= UL_RESTART_AT ? UL_ATTACH_RESTART : UL_ATTACH;
    }
    if (u->st != UL_WAIT && u->st != UL_NONE) {
        return UL_NOTHING;                      /* no cable, or found: a computer that sleeps later is left alone */
    }
    if (host) {
        if (u->host_ms < 0) {
            u->host_ms = (int32_t)((now - u->t0) / 1000);
        }
        if (++u->seen >= UL_HOST_POLLS) {
            u->st = UL_HOST;
            return UL_SAY_HOST;
        }
        return UL_NOTHING;
    }
    u->seen = 0;
    if (u->st == UL_NONE || now < u->until) {
        return UL_NOTHING;
    }
    if (u->tries < UL_TRIES) {
        return ul_retry(u, now);
    }
    u->st = UL_NONE;
    return UL_SAY_NONE;
}
