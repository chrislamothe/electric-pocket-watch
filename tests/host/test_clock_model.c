/* Host tests for main/clock_model.c. Build and run: make -C tests/host */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clock_model.h"

static int s_fail, s_run;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        s_run++;                                                                          \
        if (!(cond)) {                                                                    \
            s_fail++;                                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
        }                                                                                 \
    } while (0)

#define FP 0x1234u
#define E_LAB (-7480000)          /* -7480 ppm, the 1.75C lab default */

static cm_cal_t cal(int32_t e, int32_t sd, uint16_t state)
{
    cm_cal_t c = {.state = state, .fingerprint = FP, .err_ppb = e, .sd_ppb = sd};
    cm_cal_seal(&c);
    return c;
}

/* An interval whose sleep clock really ran at e_true. */
static cm_obs_t obs(double hours_asleep, double e_true_ppb, int64_t noise_us)
{
    int64_t T = (int64_t)(hours_asleep * 3600e6);                /* true sleep */
    int64_t B = (int64_t)llround((double)T * (1.0 + e_true_ppb / 1e9));
    cm_obs_t o = {.sleep_us = B, .awake_us = 60000000, .raw_err_us = B - T + noise_us, .ref_unc_us = 100000,
                  .fingerprint = FP};
    return o;
}

static void test_inverse_exact(void)
{
    /* 2880 x 30 s true sleeps (24 h) at -7516 ppm: summed correction recovers the true time to 1 us. */
    const int32_t e = -7516000;
    const int64_t T = 30000000;
    int64_t rem = 0, sum_b = 0, sum_t = 0;
    for (int i = 0; i < 2880; i++) {
        int64_t B = (int64_t)llround((double)T * (1.0 + e / 1e9));
        sum_b += B;
        sum_t += B + cm_sleep_correction_us(B, e, &rem);
    }
    double exact = (double)sum_b / (1.0 + e / 1e9);
    CHECK(fabs((double)sum_t - exact) <= 1.0);
    CHECK(llabs(sum_t - 2880 * T) <= 2880);                       /* only the per-sleep llround above */
}

static void test_remainder_carry(void)
{
    /* One million 1 us sleeps: each correction is a fraction of a microsecond, the total is not lost. */
    const int32_t e = -7516000;
    int64_t rem = 0, total = 0;
    for (int i = 0; i < 1000000; i++) {
        total += cm_sleep_correction_us(1, e, &rem);
    }
    int64_t rem2 = 0;
    int64_t once = cm_sleep_correction_us(1000000, e, &rem2);
    CHECK(total == once);
    CHECK(total == 7572);                                         /* 1e6 * 7516e-6 / (1 - 7516e-6) = 7572.9 */
}

static void test_zero_and_sign(void)
{
    int64_t rem = 0;
    CHECK(cm_sleep_correction_us(30000000, 0, &rem) == 0);
    CHECK(cm_sleep_correction_us(0, E_LAB, &rem) == 0);
    CHECK(cm_sleep_correction_us(-5, E_LAB, &rem) == 0);
    rem = 0;
    CHECK(cm_sleep_correction_us(30000000, E_LAB, &rem) > 0);     /* slow clock: true time is longer */
    rem = 0;
    CHECK(cm_sleep_correction_us(30000000, 5000000, &rem) < 0);
}

static void test_long_sleep_no_overflow(void)
{
    int64_t rem = 0;
    int64_t B = 30LL * 24 * 3600 * 1000000;                       /* 30 days in one call */
    int64_t c = cm_sleep_correction_us(B, E_LAB, &rem);
    double exact = (double)B / (1.0 + E_LAB / 1e9) - (double)B;
    CHECK(fabs((double)c - exact) <= 2.0);
    CHECK(cm_sleep_unc_us(B, 50000) > 0);
    rem = 0;
    CHECK(cm_sleep_correction_us(1000000, 2000000000, &rem) < 0); /* absurd rate clamped, no crash */
}

static void test_uncertainty(void)
{
    CHECK(cm_sleep_unc_us(3600000000LL, 50000) == 360000);        /* 1 h at 2 x 50 ppm = 0.36 s */
    CHECK(cm_sleep_unc_us(1, 50000) == 1);                        /* rounded up */
    CHECK(cm_elapsed_unc_us(86400000000LL) == 1728000);           /* 1 day at 20 ppm */
    CHECK(cm_degraded(false, 0));
    CHECK(!cm_degraded(true, 5000000));
    CHECK(cm_degraded(true, 61000000));
}

static void test_seal(void)
{
    cm_cal_t c = cal(E_LAB, 50000, CM_CAL_CANDIDATE);
    CHECK(cm_cal_valid(&c));
    c.err_ppb++;
    CHECK(!cm_cal_valid(&c));
    cm_cal_t z;
    memset(&z, 0, sizeof(z));
    CHECK(!cm_cal_valid(&z));
}

static void test_plausible(void)
{
    cm_obs_t o = obs(24, E_LAB + 1500000, 0);                    /* a unit 1500 ppm away, a day */
    CHECK(cm_plausible(&o, E_LAB));
    o.raw_err_us += 3600000000LL;                                /* and the clock put on by an hour */
    CHECK(!cm_plausible(&o, E_LAB));
    cm_obs_t s = obs(0.01, E_LAB, 300000);                       /* seconds asleep: the references cover it */
    s.ref_unc_us = 400000;
    CHECK(cm_plausible(&s, E_LAB));
}

static void test_validate_and_qualify(void)
{
    cm_cal_t c = cal(E_LAB, 50000, CM_CAL_CANDIDATE);
    cm_obs_t good = obs(20, E_LAB + 30000, 0);                   /* 30 ppm off: within 2 x 50 ppm */
    cm_obs_t bad = obs(20, E_LAB + 400000, 0);                   /* 400 ppm off */
    cm_obs_t short_ = obs(0.4, E_LAB + 400000, 0);               /* too little sleep to judge */
    cm_obs_t vague = obs(5, E_LAB + 400000, 0);                  /* 5 h between references good to 1 s: 56 ppm */
    vague.ref_unc_us = 1000000;
    cm_obs_t other = good;
    other.fingerprint = FP + 1;
    CHECK(cm_validate(&c, &good) == CM_VAL_PASS);
    CHECK(cm_validate(&c, &bad) == CM_VAL_FAIL);
    CHECK(cm_validate(&c, &short_) == CM_VAL_SKIP);
    CHECK(cm_validate(&c, &vague) == CM_VAL_SKIP);
    CHECK(cm_validate(&c, &other) == CM_VAL_SKIP);

    CHECK(cm_cal_note(&c, CM_VAL_PASS) && c.state == CM_CAL_CANDIDATE);
    CHECK(cm_cal_note(&c, CM_VAL_PASS) && c.state == CM_CAL_QUALIFIED);
    CHECK(!cm_cal_note(&c, CM_VAL_SKIP) && c.state == CM_CAL_QUALIFIED);
    CHECK(cm_cal_note(&c, CM_VAL_FAIL) && c.state == CM_CAL_CANDIDATE && c.passes == 0);
}

static void test_fit(void)
{
    cm_obs_t o[5] = {obs(20, -9000000, 0), obs(20, -7000000, 0), obs(20, -7040000, 0), obs(10, -7020000, 0),
                     obs(0.4, -9000000, 0)};
    int32_t e, sd;
    CHECK(cm_fit(o + 1, 4, FP, &e, &sd));                         /* the 0.4 h interval is ignored */
    CHECK(abs(e - (-7020000)) < 2000);
    CHECK(sd >= CM_FIT_MIN_SD_PPB && sd < CM_FIT_MIN_SD_PPB + 5000);
    CHECK(cm_fit(o + 1, 1, FP, &e, &sd) && abs(e + 7000000) < 100 && sd == CM_FIT_ONE_SD_PPB);   /* one is a start */
    CHECK(!cm_fit(o + 4, 1, FP, &e, &sd));                        /* nothing usable */
    CHECK(!cm_fit(o, 5, FP + 1, &e, &sd));                        /* other configuration */
    cm_obs_t w[5] = {obs(20, -9000000, 0), o[1], o[1], o[1], o[1]};
    CHECK(cm_fit(w, 5, FP, &e, &sd) && abs(e + 7000000) < 100);   /* only the newest CM_FIT_MAX_OBS count */
}

static void test_promote(void)
{
    /* Watch-firmware truth is -7020 ppm while the default says -7480 (the run-6 situation). */
    cm_cal_t cur = cal(E_LAB, 50000, CM_CAL_CANDIDATE), out;
    cm_obs_t o[3] = {obs(20, -7010000, 0), obs(20, -7030000, 0), obs(20, -7020000, 0)};
    CHECK(cm_promote(&cur, o, 3, &out));
    CHECK(abs(out.err_ppb - (-7020000)) < 15000);
    CHECK(out.state == CM_CAL_CANDIDATE && out.source == CM_CAL_SRC_FITTED && out.passes == 1);
    CHECK(cm_cal_valid(&out));
    CHECK(cm_validate(&out, &o[2]) == CM_VAL_PASS);

    /* A better fit takes over from a qualified record without starting from nothing. */
    cm_cal_t q = cal(-7060000, 25000, CM_CAL_QUALIFIED);
    CHECK(cm_promote(&q, o, 3, &out) && out.state == CM_CAL_QUALIFIED && out.passes == CM_QUALIFY_PASSES);

    /* The current record already predicts the held-out interval better: no promotion. */
    cm_cal_t good = cal(-7020000, 20000, CM_CAL_QUALIFIED);
    cm_obs_t o2[3] = {obs(20, -7300000, 0), obs(20, -7300000, 0), obs(20, -7020000, 0)};
    CHECK(!cm_promote(&good, o2, 3, &out));
    CHECK(cm_promote(&cur, o, 2, &out));                          /* one to fit, one held out */
    CHECK(!cm_promote(&cur, o, 1, &out));

    /* A miss that the references themselves could explain changes nothing. */
    cm_cal_t near = cal(-7021000, 25000, CM_CAL_QUALIFIED);       /* 1 ppm off: 72 ms over 20 h, references +-100 ms */
    CHECK(!cm_promote(&near, o, 3, &out));

    /* One wild interval (say a wrong time set by hand) neither becomes the record nor joins the fit. */
    cm_obs_t o3[3] = {obs(20, -7020000, 0), obs(20, -7022000, 0), obs(20, -7900000, 0)};
    CHECK(!cm_promote(&near, o3, 3, &out) || abs(out.err_ppb + 7021000) < 5000);
}

/* Someone else's watch: 600 ppm away from the default. Synced after 1, 2, 4... hours it knows its rate after
 * the second sync and is qualified after the third. */
static void test_learn_other_unit(void)
{
    const double truth = -6880000;
    cm_cal_t c = cal(E_LAB, 60000, CM_CAL_CANDIDATE);
    cm_obs_t h[6];
    int n = 0;
    for (int hours = 1; hours <= 8; hours *= 2) {
        h[n] = obs(hours * 0.97, truth + (n % 2 ? 9000 : -9000), n % 2 ? 15000 : -15000);
        h[n].ref_unc_us = 60000;
        cm_val_t v = cm_validate(&c, &h[n]);
        CHECK(v != CM_VAL_SKIP);
        cm_cal_note(&c, v);
        n++;
        cm_cal_t p;
        if (cm_promote(&c, h, n, &p)) {
            c = p;
        }
        if (n >= 2) {
            CHECK(fabs(c.err_ppb - truth) < 20000);
        }
    }
    CHECK(c.state == CM_CAL_QUALIFIED && c.source == CM_CAL_SRC_FITTED);
}


/* Intervals from the Dec 2026 sync histories (span s, shown error us; trim code 0). */
static const cm_rtc_obs_t RTC_206[] = {
    {173160, -4673037, 0, 0}, {247680, -5877374, 0, 0}, {74880, -1403594, 0, 0}, {118440, -2728124, 0, 0},
    {129240, -2942643, 0, 0}, {27720, -562183, 0, 0},   {59040, -1395586, 0, 0}, {28800, -629321, 0, 0},
    {59760, -1470114, 0, 0},  {22320, -486852, 0, 0},   {60840, -1623045, 0, 0},
};
static const cm_rtc_obs_t RTC_175B[] = {
    {522752, -18819655, 0, 0}, {250290, -9123505, 0, 0}, {71864, -2485885, 0, 0},
    {40489, -1410043, 0, 0},   {178523, -6481331, 0, 0}, {28876, -854670, 0, 0},
};

static void test_rtc_fit_real(void)
{
    int32_t r, sd;
    int used;
    CHECK(cm_rtc_fit(RTC_206, 11, 0, &r, &sd, &used));
    printf("  2.06: %+.1f ppm sd %.1f, %d intervals, code %d, bound %.1f ppm\n", r / 1000.0, sd / 1000.0, used,
           cm_rtc_code(r), cm_rtc_bound_ppb(true, r, sd, cm_rtc_code(r)) / 1000.0);
    CHECK(r < -20000 && r > -26000);
    CHECK(cm_rtc_code(r) == -6);
    CHECK(cm_rtc_fit(RTC_175B, 6, 0, &r, &sd, &used));
    printf("  1.75-B: %+.1f ppm sd %.1f, %d intervals, code %d, bound %.1f ppm\n", r / 1000.0, sd / 1000.0, used,
           cm_rtc_code(r), cm_rtc_bound_ppb(true, r, sd, cm_rtc_code(r)) / 1000.0);
    CHECK(r < -32000 && r > -38000);
    CHECK(cm_rtc_code(r) == -9);
    /* untrimmed, the fitted rate is inside the bound the clock now states */
    CHECK(cm_rtc_bound_ppb(true, r, sd, 0) >= -r);
    CHECK(cm_rtc_bound_ppb(false, 0, 0, 0) == CM_RTC_UNTRIMMED_PPB);
}

static void test_rtc_fit_rules(void)
{
    const int32_t H = 3600;
    int32_t r, sd;
    int used;
    /* one interval, or too little span: no fit */
    cm_rtc_obs_t one[] = {{86400, -3000000, 0, 0}};
    CHECK(!cm_rtc_fit(one, 1, 0, &r, &sd, &used));
    cm_rtc_obs_t shortspan[] = {{2 * H, -240000, 0, 0}, {11 * H, -1386000, 0, 0}};
    CHECK(!cm_rtc_fit(shortspan, 2, 0, &r, &sd, &used));
    shortspan[0] = (cm_rtc_obs_t){4 * H, -504000, 0, 0};
    CHECK(cm_rtc_fit(shortspan, 2, 0, &r, &sd, &used) && r == -35000);
    shortspan[1].span_s = 7 * H;
    CHECK(!cm_rtc_fit(shortspan, 2, 0, &r, &sd, &used));
    /* a new watch's first two checks, 6.5 h apart: enough */
    cm_rtc_obs_t first[] = {{23400, -819000 + 20000, 0, 0}, {23400, -819000 - 20000, 0, 0}};
    CHECK(cm_rtc_fit(first, 2, 0, &r, &sd, &used) && r == -35000 && cm_rtc_code(r) == -9);
    /* short and unknown-code intervals skipped */
    cm_rtc_obs_t mixed[] = {{3600, -500000, 0, 0}, {86400, -3024000, 0, 0}, {86400, -3024000, CM_RTC_CODE_UNKNOWN, 0},
                            {86400, -3024000, 0, 0}};
    CHECK(cm_rtc_fit(mixed, 4, 0, &r, &sd, &used) && used == 2 && r == -35000);
    /* trimmed intervals give the RTC's own rate back: -35 ppm RTC, code -9 leaves +1.621 ppm */
    int64_t resid = -35000 + 9 * CM_RTC_STEP_PPB;           /* ppb */
    cm_rtc_obs_t trimmed[] = {{86400, -35000LL * 86400 / 1000, 0, 0}, {172800, resid * 172800 / 1000, -9, 0},
                              {86400, resid * 86400 / 1000, -9, 0}};
    CHECK(cm_rtc_fit(trimmed, 3, 0, &r, &sd, &used) && used == 3 && r == -35000 && sd == 0);
    CHECK(cm_rtc_bound_ppb(true, r, sd, -9) == resid + CM_RTC_MIN_BOUND_PPB);
    /* an interrupted interval (RTC set by hand in between) is dropped as an outlier, the newest one too */
    cm_rtc_obs_t outl[] = {{86400, -3024000, 0, 0}, {86400, -3024000, 0, 0}, {86400, +20000000, 0, 0},
                           {86400, -3024000, 0, 0}};
    CHECK(cm_rtc_fit(outl, 3, 0, &r, &sd, &used) && used == 2 && r == -35000);
    CHECK(cm_rtc_fit(outl, 4, 0, &r, &sd, &used) && used == 3 && r == -35000);
    /* another rate from some day on: two checks that agree are enough, however many there were before */
    cm_rtc_obs_t step[10];
    for (int i = 0; i < 10; i++) {
        step[i] = (cm_rtc_obs_t){86400, (i < 8 ? -23LL : -79LL) * 86400, 0, 0};
    }
    CHECK(cm_rtc_fit(step, 9, 0, &r, &sd, &used) && used == 8 && r == -23000);
    CHECK(cm_rtc_fit(step, 10, 0, &r, &sd, &used) && used == 2 && r == -79000);
    /* checks from before the registers were put right (since) count only where they agree with a newer one */
    CHECK(!cm_rtc_fit(step, 10, 10, &r, &sd, &used));
    cm_rtc_obs_t after[4] = {{86400, -23LL * 86400, 0, 0}, {86400, -79LL * 86400, 0, 0}, {86400, -79LL * 86400, 0, 0},
                             {23400, -50LL * 23400, 0, 1}};
    CHECK(!cm_rtc_fit(after, 4, 3, &r, &sd, &used));
    after[3].err_us = -24LL * 23400;
    CHECK(cm_rtc_fit(after, 4, 3, &r, &sd, &used) && used == 2 && r < -23000 && r > -24000);
    /* codes: nearest step, clamped */
    CHECK(cm_rtc_code(0) == 0);
    CHECK(cm_rtc_code(2034) == 0 && cm_rtc_code(2035) == 1 && cm_rtc_code(-2035) == -1);
    CHECK(cm_rtc_code(-1000000) == CM_RTC_CODE_MIN && cm_rtc_code(1000000) == CM_RTC_CODE_MAX);
}

/* What the watches had in their history, and what comes next. */
static void test_rtc_judge_real(void)
{
    /* 1.75-B, Dec 27: 19 s in 6 days without trim, +0.4 s with it */
    cm_rtc_obs_t b[] = {{522752, -18819000, 0, 0}, {250290, -9123000, 0, 0}, {178523, -6481000, 0, 0},
                        {669468, -24077000, 0, 0}, {542412, 391000, -9, 0}};
    cm_rtc_state_t s = cm_rtc_judge(b, 5, 0);
    CHECK(s.ok && s.follows && s.newest_ok && s.used == 5 && s.code == -9);

    /* 2.06: three checks at -23 ppm, two batteries later 29 s lost in 6 days with the trim on. One bad check: the
     * trim stays, and it is checked again soon. */
    cm_rtc_obs_t a[8] = {{247690, -5877000, 0, 0}, {118597, -2728000, 0, 0}, {129242, -2942000, 0, 0},
                         {527103, -29053000, -6, 2}};
    s = cm_rtc_judge(a, 4, 0);
    CHECK(s.ok && s.follows && !s.newest_ok && s.used == 3 && s.code == -6);
    CHECK(cm_rtc_state_bound_ppb(&s, -6) > 55000 && cm_rtc_state_bound_ppb(&s, -6) < 65000);  /* what it just did */
    /* had the next one been fine again: lost time, daily checks */
    a[4] = (cm_rtc_obs_t){23400, 25000, -6, 2};
    s = cm_rtc_judge(a, 5, 0);
    CHECK(s.ok && s.follows && s.newest_ok && s.used == 4 && s.code == -6);
    CHECK(cm_rtc_state_bound_ppb(&s, -6) < CM_RTC_MIN_BOUND_PPB + CM_RTC_STEP_PPB / 2);
    /* it was not (Dec 28): the chip runs at another rate since it lost its power. 0.19.5 took this for a trim
     * that works backwards. */
    a[4] = (cm_rtc_obs_t){23551, -1294000, -6, 2};
    s = cm_rtc_judge(a, 5, 0);
    CHECK(s.ok && s.follows && s.newest_ok && s.used == 2 && s.code == -20 && s.rate_ppb < -79000 && s.rate_ppb > -80000);

    /* 0.19.5 had set the trim to 0 by then, so the next check shows what the chip does without it.
     * It follows: -79 ppm. The trim for that rate at once, and it stays while the checks agree. */
    a[5] = (cm_rtc_obs_t){18000, -79 * 18000, 0, 2};
    s = cm_rtc_judge(a, 6, 0);
    CHECK(s.ok && s.follows && s.newest_ok && s.used == 3 && s.code == -20);
    a[6] = (cm_rtc_obs_t){23400, 2 * 23400, -20, 2};
    s = cm_rtc_judge(a, 7, 0);
    CHECK(s.ok && s.follows && s.newest_ok && s.used == 4 && s.code == -20);
    /* It ignores the trim (-55 either way): no trim is set on one check, none is left after the second. */
    a[5].err_us = -55 * 18000;
    s = cm_rtc_judge(a, 6, 0);
    CHECK(!s.ok && s.follows);
    a[6] = (cm_rtc_obs_t){23400, -55 * 23400, 0, 2};
    s = cm_rtc_judge(a, 7, 0);
    CHECK(!s.follows && s.code == 0);
    /* It works backwards (-23 without): off as soon as a second check says so. */
    a[5].err_us = -23 * 18000;
    CHECK(cm_rtc_judge(a, 6, 0).code == -6);
    a[6] = (cm_rtc_obs_t){23400, -55 * 23400, -6, 2};
    s = cm_rtc_judge(a, 7, 0);
    CHECK(!s.follows && s.code == 0);
    CHECK(!s.newest_ok && cm_rtc_state_bound_ppb(&s, 0) > 79000);      /* the bound covers what it may do now */
    a[7] = (cm_rtc_obs_t){23400, -23 * 23400, 0, 2};
    s = cm_rtc_judge(a, 8, 0);
    CHECK(!s.follows && s.ok && s.newest_ok && s.code == 0);

    /* The registers were wrong and have been put right after a[5]: nothing is set until a check says how the chip
     * runs now. If that is -23 again, the checks from before the battery change count once more. */
    a[5].err_us = -79 * 18000;
    s = cm_rtc_judge(a, 6, 6);
    CHECK(!s.ok && s.follows && cm_rtc_state_bound_ppb(&s, 0) == CM_RTC_UNTRIMMED_PPB);
    a[6] = (cm_rtc_obs_t){23400, -23 * 23400, 0, 3};
    s = cm_rtc_judge(a, 7, 6);
    CHECK(s.ok && s.follows && s.newest_ok && s.used == 4 && s.code == -6);
    a[7] = (cm_rtc_obs_t){23400, 1 * 23400, -6, 3};
    s = cm_rtc_judge(a, 8, 6);
    CHECK(s.ok && s.follows && s.newest_ok && s.code == -6);
}

static double rnd1(void) { return rand() / (RAND_MAX + 1.0); }
static double gauss(void)
{
    double g = 0;
    for (int i = 0; i < 12; i++) {
        g += rnd1();
    }
    return g - 6;
}

/* The loop as clock.c runs it: a check, judge, set the trim, next check after 6.5 h or a day. gain: how far the
 * chip follows its register (1 = as documented). p_loss: share of the checks with lost time in them. At check
 * change_at the rate moves by change; cut: because the chip lost its power. */
typedef struct {
    double days, off_s, plain_s;                /* error of the watch, and of the same watch without a trim */
    double tail;                                /* s a day, worst of the last 10 checks */
    double worse_days;                          /* longest stretch worse than without a trim */
    int max_code, given_up;
} loop_t;

static void rtc_loop(loop_t *l, double r0, double gain, double p_loss, int change_at, double change, bool cut)
{
    enum { N = 32, CHECKS = 120 };
    cm_rtc_obs_t h[N];
    int n = 0, code = 0, soon = 0;
    double temp = 0, worse = 0;
    bool daily = false;
    for (int k = 0; k < CHECKS; k++) {
        double r = r0 + (change_at && k >= change_at ? change : 0) + temp;
        temp = 0.7 * temp + 1500 * gauss();                     /* ppb: a room, 5 K more or less */
        int64_t span = daily ? 86400 : 23400;
        double seen = r - gain * code * CM_RTC_STEP_PPB;
        double err = seen * span / 1000 + 14000 * gauss() - (rnd1() < p_loss ? 30e6 * rnd1() : 0);
        if (n == N) {
            memmove(h, h + 1, sizeof(h[0]) * (N - 1));
            n--;
        }
        h[n++] = (cm_rtc_obs_t){span, (int64_t)(err / 1000) * 1000, (int8_t)code, cut && k >= change_at};
        double day = fabs(seen) * 86400e-9, plain = fabs(r) * 86400e-9;
        l->days += span / 86400.0;
        l->off_s += day * span / 86400;
        l->plain_s += plain * span / 86400;
        worse = day > plain + 0.4 ? worse + span / 86400.0 : 0;
        l->worse_days = fmax(l->worse_days, worse);
        l->tail = k >= CHECKS - 10 ? fmax(l->tail, day) : l->tail;
        cm_rtc_state_t s = cm_rtc_judge(h, n, 0);
        soon -= soon > 0;
        if (!s.follows || s.ok) {
            soon = abs(s.code - code) > 1 ? 2 : soon;
            l->given_up += code && !s.code && !s.follows;
            code = s.code;
        }
        l->max_code = abs(code) > l->max_code ? abs(code) : l->max_code;
        daily = s.ok && s.newest_ok && !soon;
    }
}

static loop_t rtc_loops(const char *what, double gain, double p_loss, int change_at, bool cut)
{
    loop_t l = {0};
    srand(7);
    for (int i = 0; i < 1000; i++) {
        rtc_loop(&l, -60000 + 80000 * rnd1(), gain, p_loss, change_at, (i & 1 ? 1 : -1) * (15000 + 60000 * rnd1()), cut);
    }
    printf("  RTC %-34s %.2f s a day (%.2f without trim), longest worse than without %4.1f days, codes to %d, "
           "given up %d times\n", what, l.off_s / l.days, l.plain_s / l.days, l.worse_days, l.max_code, l.given_up);
    return l;
}

static void test_rtc_loop(void)
{
    loop_t l = rtc_loops("as documented:", 1, 0, 0, false);
    CHECK(l.given_up == 0 && l.off_s < 0.1 * l.plain_s && l.tail < 0.9);
    l = rtc_loops("losing time once in 30 checks:", 1, 0.03, 0, false);
    CHECK(l.given_up == 0 && l.off_s < 0.1 * l.plain_s && l.tail < 0.9);
    l = rtc_loops("with another rate from one day on:", 1, 0, 40, false);
    CHECK(l.given_up < 60 && l.off_s < 0.08 * l.plain_s && l.tail < 0.9);
    l = rtc_loops("the same after a power cut:", 1, 0, 40, true);
    CHECK(l.given_up == 0 && l.off_s < 0.08 * l.plain_s && l.tail < 0.9);
    l = rtc_loops("that ignores the trim:", 0, 0, 0, false);
    CHECK(l.off_s < 1.01 * l.plain_s && l.max_code < 20);
    l = rtc_loops("that works backwards:", -1, 0, 0, false);
    CHECK(l.off_s < 1.1 * l.plain_s && l.max_code < 20 && l.worse_days < 14);
    l = rtc_loops("backwards and losing time:", -1, 0.03, 0, false);
    CHECK(l.off_s < 1.1 * l.plain_s && l.max_code < CM_RTC_CODE_MAX && l.worse_days < 14);
}

int main(void)
{
    test_inverse_exact();
    test_remainder_carry();
    test_zero_and_sign();
    test_long_sleep_no_overflow();
    test_uncertainty();
    test_seal();
    test_plausible();
    test_validate_and_qualify();
    test_fit();
    test_promote();
    test_learn_other_unit();
    test_rtc_fit_real();
    test_rtc_fit_rules();
    test_rtc_judge_real();
    test_rtc_loop();
    printf("%d checks, %d failed\n", s_run, s_fail);
    return s_fail ? 1 : 0;
}
