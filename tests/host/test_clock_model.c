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

static void test_validate_and_qualify(void)
{
    cm_cal_t c = cal(E_LAB, 50000, CM_CAL_CANDIDATE);
    cm_obs_t good = obs(20, E_LAB + 30000, 0);                   /* 30 ppm off: within 2 x 50 ppm */
    cm_obs_t bad = obs(20, E_LAB + 400000, 0);                   /* 400 ppm off */
    cm_obs_t short_ = obs(1, E_LAB + 400000, 0);                 /* too little sleep to judge */
    cm_obs_t other = good;
    other.fingerprint = FP + 1;
    CHECK(cm_validate(&c, &good) == CM_VAL_PASS);
    CHECK(cm_validate(&c, &bad) == CM_VAL_FAIL);
    CHECK(cm_validate(&c, &short_) == CM_VAL_SKIP);
    CHECK(cm_validate(&c, &other) == CM_VAL_SKIP);

    CHECK(cm_cal_note(&c, CM_VAL_PASS) && c.state == CM_CAL_CANDIDATE);
    CHECK(cm_cal_note(&c, CM_VAL_PASS) && c.state == CM_CAL_QUALIFIED);
    CHECK(!cm_cal_note(&c, CM_VAL_SKIP) && c.state == CM_CAL_QUALIFIED);
    CHECK(cm_cal_note(&c, CM_VAL_FAIL) && c.state == CM_CAL_CANDIDATE && c.passes == 0);
}

static void test_fit(void)
{
    cm_obs_t o[4] = {obs(20, -7000000, 0), obs(20, -7040000, 0), obs(10, -7020000, 0), obs(1, -9000000, 0)};
    int32_t e, sd;
    CHECK(cm_fit(o, 4, FP, &e, &sd));                             /* the 1 h interval is ignored */
    CHECK(abs(e - (-7020000)) < 2000);
    CHECK(sd >= CM_MIN_SD_PPB && sd < 30000);
    CHECK(!cm_fit(o, 1, FP, &e, &sd));                            /* one usable interval is not enough */
    CHECK(!cm_fit(o, 4, FP + 1, &e, &sd));                        /* other configuration */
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

    /* The current record already predicts the held-out interval better: no promotion. */
    cm_cal_t good = cal(-7020000, 20000, CM_CAL_QUALIFIED);
    cm_obs_t o2[3] = {obs(20, -7300000, 0), obs(20, -7300000, 0), obs(20, -7020000, 0)};
    CHECK(!cm_promote(&good, o2, 3, &out));
    CHECK(!cm_promote(&cur, o, 2, &out));                         /* needs two to fit plus one held out */
}

int main(void)
{
    test_inverse_exact();
    test_remainder_carry();
    test_zero_and_sign();
    test_long_sleep_no_overflow();
    test_uncertainty();
    test_seal();
    test_validate_and_qualify();
    test_fit();
    test_promote();
    printf("%d checks, %d failed\n", s_run, s_fail);
    return s_fail ? 1 : 0;
}
