#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Battery log records, and the discharge run that the System page shows. Plain C, tested on the host
 * (tests/host).
 */

#define FLAG_USB        0x01
#define FLAG_STATS      0x10                    /* reset/pon/poff hold interval sleep stats (v0.16.2) */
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

/* ---------------------------------------------------------------- full runs, for the battery's own curve */

#define FULL_START_MV   4080                    /* at rest, off a charger that was done ... */
#define FULL_SURE_MV    4130                    /* ... or unplugged so late that it hardly matters */
#define FULL_END_MV     3420
#define FULL_MIN_S      (12 * 3600)            /* shorter ones: mostly screen time, too few rest readings */

/* The power chip keeps the reason of its last power-off for as long as it has power. A start without one
 * means that it had none: the battery was out (2.06 on Dec 14 and 21, 1.75C on Dec 14: their battery changes). */
static inline bool battery_changed(const rec_t *r)
{
    return r->why == WHY_BOOT && r->reset == RESET_POWERON && r->poff == 0;
}

/* The last run from full to empty on the battery that is attached now: records first..last. */
typedef struct {
    uint32_t from;                              /* records before this one: another battery */
    bool found;
    uint32_t first, last;
    uint32_t on_s;
    bool done, start_done;                      /* charger done at the last record on USB; at the run's start */
    runs_t t;
} full_run_t;

/* Feed the records oldest first. */
static inline void full_run_add(full_run_t *f, const rec_t *r)
{
    if (r->seq < f->from) {
        return;
    }
    if (battery_changed(r)) {
        *f = (full_run_t){.from = r->seq};
    }
    bool was = f->t.in_run;
    runs_add(&f->t, r);
    if (r->flags & FLAG_USB) {
        f->done = ((r->flags >> 1) & 3) == 0;
    }
    if (!was && f->t.in_run) {
        f->start_done = f->done;
    }
    const run_t *d = &f->t.run;
    if (was && !f->t.in_run && d->start.mv >= (f->start_done ? FULL_START_MV : FULL_SURE_MV) &&
        d->last.mv <= FULL_END_MV && d->on_s >= FULL_MIN_S) {
        f->found = true;
        f->first = d->start.seq;
        f->last = d->last.seq;
        f->on_s = d->on_s;
    }
}

/* One record of such a run as a point for bm_curve_from_run(): *used goes up by the hours since the last one,
 * lit ones counted screen_factor times. prev = NULL for the first. */
static inline int run_point(const rec_t *prev, const rec_t *r, int screen_factor, float *used)
{
    if (prev) {
        *used += run_on_s(prev, r);
        if ((r->flags & FLAG_STATS) && r->why != WHY_BOOT) {
            *used += (float)(screen_factor - 1) * r->reset * 10;
        }
    }
    return r->why == WHY_SLEEP || r->why == WHY_EMPTY ? r->mv : 0;      /* awake ones sag under the screen */
}
