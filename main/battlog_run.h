#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Battery log records, and the discharge run that the System page shows. Plain C, tested on the host
 * (tests/host).
 */

#define FLAG_USB        0x01
#define RESET_POWERON   1                       /* esp_reset_reason(): the power had been off */
#define RUN_MIN_S       1800                    /* shorter runs do not replace the last one */

enum { WHY_UNKNOWN, WHY_BOOT, WHY_SLEEP, WHY_IDLE, WHY_AWAKE, WHY_EMPTY, WHY_OFF };

typedef struct __attribute__((packed)) {
    uint32_t seq;                               /* 0xFFFFFFFF = empty slot */
    uint32_t epoch;                             /* 0 if the clock was not set */
    uint32_t uptime_s;
    uint16_t boot;
    uint16_t mv;                                /* 0 = no reading */
    int8_t gauge;
    uint8_t flags;                              /* bit0 USB, bits[3:1] charge state */
    uint16_t wakes_button, wakes_tap, wakes_motion;
    uint8_t magic[4];                           /* "PWBL": rejects leftover factory/garbage data */
    uint8_t why;                                /* WHY_*; 0 in records written before v0.8.4 */
    uint8_t reset;                              /* boot records: esp_reset_reason() */
    uint8_t pon, poff;                          /* boot records: PMIC power-on / power-off source */
} rec_t;

/* A run goes from the first battery sample after USB power to the last one before USB came back, the battery
 * was empty, or now. Its length is the time switched on: hours spent powered off, and attempts to start on
 * an empty battery, do not count. */
typedef struct {
    rec_t start, last;
    uint32_t on_s;
} run_t;

typedef struct {
    bool in_run, have_done;
    bool flat;                                  /* ended empty and not charged since */
    run_t run, done;
} runs_t;

/* Seconds switched on from one record to the next. The wall clock is the better measure (uptime runs up to
 * 1 % short across sleep) unless it was set in between. */
static inline uint32_t run_on_s(const rec_t *a, const rec_t *b)
{
    if (b->why == WHY_BOOT && b->reset == RESET_POWERON) {
        return 0;
    }
    bool clock = a->epoch && b->epoch >= a->epoch;
    uint32_t e = clock ? b->epoch - a->epoch : 0;
    if (a->boot != b->boot || b->uptime_s < a->uptime_s) {
        return e < 3600 ? e : 0;                /* a restart: records are at most 15 min apart */
    }
    uint32_t u = b->uptime_s - a->uptime_s;
    return clock && e >= u && e <= u + u / 50 + 10 ? e : u;
}

/* Feed the records oldest first. */
static inline void runs_add(runs_t *t, const rec_t *r)
{
    bool usb = r->flags & FLAG_USB, empty = r->why == WHY_EMPTY;
    if (usb || (r->why != WHY_BOOT && !empty)) {
        t->flat = false;                        /* charged, or running again on another battery */
    }
    if (!usb && r->mv && !t->flat) {
        if (t->in_run) {
            t->run.on_s += run_on_s(&t->run.last, r);
        } else {
            t->in_run = true;
            t->run.start = *r;
            t->run.on_s = 0;
        }
        t->run.last = *r;
    }
    if (t->in_run && (usb || empty)) {
        t->in_run = false;
        t->flat = empty;
        if (t->run.on_s >= RUN_MIN_S || !t->have_done) {
            t->have_done = true;
            t->done = t->run;
        }
    }
}
