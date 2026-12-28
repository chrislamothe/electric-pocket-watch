#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * What the attached battery holds and how full it is. The AXP2101 measures voltage but no current, and reports
 * a percentage but no capacity, so both come from what the watch can observe itself:
 *
 * - How full: the voltage at rest, read against a curve. The curve differs a lot between cells: 3.85 V is 59 %
 *   on the 1.75C's battery and 30 % on another 500 mAh one. A full discharge in the battery log gives the curve
 *   of the battery that is attached (bm_curve_from_run); until then a curve measured on the board's own battery
 *   is used.
 * - How much it holds: a charge from nearly empty to "done". The charger gives its set current until the cell
 *   reaches 4.2 V, then the current falls off to the termination current (bm_capacity).
 *
 * Plain C, no ESP-IDF: tested on the host (tests/host).
 */

#define BM_POINTS 11
typedef struct {
    int16_t mv[BM_POINTS];                      /* rest voltage at 0, 10 ... 100 % left */
} bm_curve_t;

int bm_percent(const bm_curve_t *c, int mv);    /* 0..100 */
bool bm_curve_ok(const bm_curve_t *c);          /* rising, and in the range of a single LiPo cell */

/* One battery record of a run: charge used since its start (any unit), rest voltage (0 = no rest reading). */
typedef struct {
    float used;
    int16_t mv;
} bm_point_t;
/* Curve from a run that went from full to empty, points oldest first. False if it says too little. */
bool bm_curve_from_run(const bm_point_t *p, int n, bm_curve_t *out);

/* The lit screen takes about this many times the current of a sleeping watch (1.75C: 6 h lit, 145 h dark). */
#define BM_SCREEN_FACTOR 24

/* One charge, followed from the plug to the charger's "done". */
typedef struct {
    int16_t start_pct;                          /* charge left when it began, -1 = unknown */
    int16_t icc_ma, iterm_ma;                   /* set current, and the one at which the charger stops */
    uint32_t cc_s, cv_s;                        /* seconds at the set current, and in the falling tail */
    uint32_t held_s;                            /* of these: charger held back (weak USB supply, heat) */
} bm_charge_t;

#define BM_START_MAX_PCT 20                     /* start fuller than this: the error of the percentage dominates */

/* mAh the whole battery holds; 0 if the charge does not say (started too full or unknown, held back). The set
 * current is good to 20 % by the data sheet; charges of one battery at 200 and 400 mA agreed within 10 %. */
int bm_capacity(const bm_charge_t *c);
