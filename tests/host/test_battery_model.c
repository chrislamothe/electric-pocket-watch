/* What the battery holds and how full it is: main/battery_model.c, and the search for a full run in the log. */
#include "battery_model.h"
#include "battlog_run.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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
#define N(a) (int)(sizeof(a) / sizeof((a)[0]))

/* Three runs from full to empty out of the battery logs of December 2026, thinned to one record in five to
 * eight: minutes of use, rest voltage. SMALL_1 and SMALL_2 are the same battery (the one that comes with the
 * 2.06, in the 1.75C), NEW_206 another make (500 mAh, in the 2.06). */
static const short SMALL_1[][2] = {      /* 74 h */
    {0, 4164}, {72, 4147}, {129, 4136}, {189, 4124}, {250, 4112}, {326, 4095}, {398, 4080}, {439, 4072},
    {500, 4061}, {560, 4048}, {621, 4035}, {696, 4019}, {757, 4007}, {817, 3994}, {878, 3983}, {938, 3971},
    {999, 3959}, {1059, 3948}, {1119, 3936}, {1180, 3924}, {1240, 3911}, {1305, 3898}, {1377, 3883}, {1437, 3868},
    {1498, 3854}, {1559, 3834}, {1619, 3830}, {1676, 3821}, {1736, 3811}, {1797, 3801}, {1872, 3790}, {1933, 3782},
    {1993, 3774}, {2054, 3767}, {2156, 3754}, {2171, 3752}, {2232, 3745}, {2292, 3738}, {2368, 3730}, {2428, 3724},
    {2489, 3718}, {2549, 3712}, {2609, 3706}, {2670, 3701}, {2730, 3697}, {2799, 3693}, {2859, 3688}, {2920, 3684},
    {2980, 3679}, {3040, 3673}, {3101, 3667}, {3161, 3662}, {3222, 3657}, {3297, 3648}, {3358, 3643}, {3418, 3636},
    {3479, 3630}, {3539, 3623}, {3600, 3618}, {3660, 3611}, {3721, 3603}, {3781, 3596}, {3842, 3589}, {3917, 3577},
    {3978, 3567}, {4038, 3558}, {4098, 3543}, {4159, 3532}, {4219, 3524}, {4280, 3513}, {4337, 3492}, {4400, 3432},
    {4460, 3346},
};
static const short SMALL_2[][2] = {      /* 75 h */
    {0, 4155}, {76, 4136}, {136, 4123}, {196, 4110}, {257, 4098}, {317, 4086}, {378, 4073}, {453, 4057},
    {514, 4044}, {574, 4033}, {635, 4021}, {695, 4008}, {756, 3997}, {816, 3986}, {892, 3972}, {952, 3959},
    {1013, 3949}, {1073, 3938}, {1133, 3927}, {1194, 3916}, {1266, 3901}, {1334, 3887}, {1380, 3876}, {1463, 3857},
    {1508, 3847}, {1569, 3835}, {1644, 3821}, {1705, 3811}, {1765, 3800}, {1826, 3791}, {1886, 3783}, {1947, 3774},
    {2007, 3767}, {2083, 3758}, {2143, 3750}, {2204, 3744}, {2264, 3737}, {2324, 3730}, {2385, 3725}, {2445, 3718},
    {2521, 3712}, {2581, 3706}, {2642, 3702}, {2710, 3698}, {2771, 3694}, {2843, 3688}, {2888, 3685}, {2949, 3681},
    {3024, 3674}, {3085, 3670}, {3145, 3664}, {3205, 3660}, {3262, 3654}, {3323, 3649}, {3398, 3641}, {3459, 3635},
    {3519, 3628}, {3580, 3622}, {3640, 3616}, {3701, 3609}, {3776, 3601}, {3837, 3595}, {3897, 3585}, {3957, 3576},
    {4018, 3567}, {4078, 3557}, {4139, 3546}, {4214, 3527}, {4275, 3520}, {4335, 3512}, {4389, 3494}, {4451, 3437},
    {4514, 3344}, {4514, 3344},
};
static const short NEW_206[][2] = {      /* 132 h */
    {0, 4144}, {121, 4119}, {227, 4106}, {332, 4096}, {453, 4089}, {559, 4085}, {664, 4083}, {770, 4077},
    {891, 4070}, {997, 4065}, {1102, 4061}, {1220, 4059}, {1325, 4056}, {1439, 4054}, {1544, 4053}, {1650, 4052},
    {1771, 4052}, {1877, 4050}, {1982, 4049}, {2088, 4048}, {2209, 4047}, {2315, 4046}, {2420, 4045}, {2549, 4040},
    {2639, 4040}, {2760, 4033}, {2866, 4025}, {2972, 4011}, {3077, 3992}, {3198, 3972}, {3304, 3957}, {3410, 3942},
    {3530, 3928}, {3636, 3918}, {3742, 3907}, {3847, 3899}, {3968, 3893}, {4074, 3892}, {4180, 3888}, {4300, 3887},
    {4406, 3885}, {4512, 3883}, {4618, 3882}, {4738, 3879}, {4844, 3877}, {4950, 3874}, {5056, 3871}, {5176, 3868},
    {5282, 3863}, {5388, 3859}, {5509, 3854}, {5614, 3848}, {5720, 3841}, {5826, 3834}, {5947, 3825}, {6052, 3816},
    {6158, 3807}, {6279, 3796}, {6384, 3786}, {6490, 3775}, {6596, 3761}, {6717, 3741}, {6822, 3722}, {6928, 3701},
    {7034, 3674}, {7155, 3644}, {7260, 3619}, {7366, 3598}, {7487, 3575}, {7593, 3552}, {7698, 3520}, {7804, 3451},
    {7913, 3348},
};

/* What the 1.75C's own battery reads: one curve for every battery until 0.19.3. */
static const bm_curve_t OLD = {{3320, 3490, 3574, 3632, 3692, 3776, 3858, 3928, 4000, 4068, 4150}};

static int points(const short (*d)[2], int n, bm_point_t *p)
{
    for (int i = 0; i < n; i++) {
        p[i] = (bm_point_t){.used = d[i][0], .mv = d[i][1]};
    }
    return n;
}

/* Largest error of the percentage over a run, in points of percent. */
static float worst(const bm_curve_t *c, const short (*d)[2], int n)
{
    float w = 0;
    for (int i = 0; i < n; i++) {
        float left = 100 * (1 - (float)d[i][0] / d[n - 1][0]);
        w = fmaxf(w, fabsf(bm_percent(c, d[i][1]) - left));
    }
    return w;
}

static void test_curve(void)
{
    bm_point_t p[200];
    bm_curve_t small, big;
    CHECK(bm_curve_from_run(p, points(SMALL_1, N(SMALL_1), p), &small));
    CHECK(bm_curve_from_run(p, points(NEW_206, N(NEW_206), p), &big));
    float next = worst(&small, SMALL_2, N(SMALL_2));
    printf("  curve learned from one run, used on the next run of that battery: %.0f points off at most (old curve %.0f)\n",
           next, worst(&OLD, SMALL_2, N(SMALL_2)));
    printf("  another make of battery: %.0f points off with the old curve, %.0f with its own\n",
           worst(&OLD, NEW_206, N(NEW_206)), worst(&big, NEW_206, N(NEW_206)));
    CHECK(next < 5 && worst(&OLD, NEW_206, N(NEW_206)) > 25 && worst(&big, NEW_206, N(NEW_206)) < 5);
    CHECK(bm_curve_ok(&small) && bm_percent(&small, 4300) == 100 && bm_percent(&small, 3300) == 0);
    CHECK(bm_percent(&OLD, 3776) == 50 && bm_percent(&OLD, 3817) == 55 && bm_percent(&OLD, 4149) == 99);

    /* too little to learn from: few readings, or a long stretch without one (screen always on) */
    CHECK(!bm_curve_from_run(p, 30, &big));
    int n = points(SMALL_1, N(SMALL_1), p);
    for (int i = 20; i < 40; i++) {
        p[i].mv = 0;
    }
    CHECK(!bm_curve_from_run(p, n, &big));
    /* a battery that never moves is no curve */
    for (int i = 0; i < n; i++) {
        p[i].mv = 3900;
    }
    CHECK(!bm_curve_from_run(p, n, &big));
}

static bm_charge_t charge(int pct, int icc, int iterm, int cc_min, int cv_min)
{
    return (bm_charge_t){.start_pct = (int16_t)pct, .icc_ma = (int16_t)icc, .iterm_ma = (int16_t)iterm,
                         .cc_s = (uint32_t)cc_min * 60, .cv_s = (uint32_t)cv_min * 60};
}

static void test_capacity(void)
{
    /* The battery that comes with the 2.06, stamped 400 mAh: charges of Dec 3 and 6 at 400 mA and of Dec 13 at
     * 200 mA (that one ended at 125 mA, a few percent short). Times read off the log, to a few minutes. */
    bm_charge_t c = charge(0, 400, 25, 21, 47);
    int a = bm_capacity(&c);
    c = charge(0, 400, 25, 19, 48);
    int b = bm_capacity(&c);
    c = charge(2, 200, 125, 51, 17);
    int d = bm_capacity(&c);
    c = charge(0, 200, 125, 149, 14);
    printf("  2.06 battery: %d, %d, %d mAh; 1.75C battery: %d mAh\n", a, b, d, bm_capacity(&c));
    CHECK(a > 220 && a < 260 && b > 220 && b < 260 && d > 200 && d < 260);
    CHECK(bm_capacity(&c) > 500 && bm_capacity(&c) < 580);

    /* started at 20 %: a fifth is missing; fuller, or from nobody knows where: no answer */
    c = charge(20, 200, 25, 120, 33);
    CHECK(abs(bm_capacity(&c) - 558) < 5);
    c.start_pct = 21;
    CHECK(bm_capacity(&c) == 0);
    c.start_pct = -1;
    CHECK(bm_capacity(&c) == 0);
    /* charger held back for more than a twentieth of the time */
    c = charge(0, 200, 25, 60, 30);
    c.held_s = 200;
    CHECK(bm_capacity(&c) > 0);
    c.held_s = 300;
    CHECK(bm_capacity(&c) == 0);
    /* nonsense */
    c = charge(0, -1, 25, 60, 30);
    CHECK(bm_capacity(&c) == 0);
    c = charge(0, 200, 25, 1, 1);
    CHECK(bm_capacity(&c) == 0);
    c = charge(0, 25, 25, 600, 0);                  /* no tail: as much current at the end as before */
    CHECK(bm_capacity(&c) == 250);
}

/* ---------------------------------------------------------------- the last full run in the log */

static full_run_t f;
static uint32_t seq, up;

static bool charging;

static void rec(int boot, int mv, bool usb, int why, int reset, int poff)
{
    rec_t r = {.seq = seq++, .uptime_s = up, .boot = (uint16_t)boot, .mv = (uint16_t)mv,
               .flags = (uint8_t)(usb ? FLAG_USB | (charging ? 1 << 1 : 0) : 2 << 1),
               .why = (uint8_t)why, .reset = (uint8_t)reset, .pon = 1, .poff = (uint8_t)poff};
    full_run_add(&f, &r);
}

static void run(int boot, int from_mv, int to_mv, int n)
{
    for (int i = 0; i < n; i++) {
        up += 900;
        rec(boot, from_mv + (to_mv - from_mv) * i / (n - 1), false, WHY_SLEEP, 0, 0);
    }
}

static void test_full_run(void)
{
    /* full to empty, then charged */
    up = 0;
    rec(1, 4190, true, WHY_AWAKE, 0, 0);
    uint32_t first = seq;
    run(1, 4150, 3352, 200);
    CHECK(!f.found);
    rec(1, 3348, false, WHY_EMPTY, 0, 0);
    CHECK(f.found && f.first == first && f.last == seq - 1 && f.on_s == 199 * 900);
    /* half a run does not replace it, nor does one that starts half full */
    rec(2, 3500, true, WHY_BOOT, RESET_POWERON, 2);
    rec(2, 4190, true, WHY_AWAKE, 0, 0);
    run(2, 4150, 3700, 100);
    rec(2, 4100, true, WHY_AWAKE, 0, 0);
    run(2, 3950, 3352, 100);
    rec(2, 3348, false, WHY_EMPTY, 0, 0);
    CHECK(f.found && f.first == first);
    /* the next full one does, also when the cable ends it just before empty */
    rec(3, 4190, true, WHY_AWAKE, 0, 0);
    first = seq;
    run(3, 4150, 3400, 150);
    rec(3, 3600, true, WHY_AWAKE, 0, 0);
    CHECK(f.found && f.first == first);
    /* 4.10 V after a charge that was not done is not full; 4.15 V is */
    charging = true;
    rec(3, 4190, true, WHY_AWAKE, 0, 0);
    run(3, 4100, 3400, 150);
    rec(3, 3600, true, WHY_AWAKE, 0, 0);
    CHECK(f.first == first);
    first = seq;
    run(3, 4150, 3400, 150);
    rec(3, 3600, true, WHY_AWAKE, 0, 0);
    CHECK(f.first == first);
    charging = false;
    rec(3, 4150, true, WHY_AWAKE, 0, 0);
    first = seq;
    run(3, 4100, 3400, 150);
    rec(3, 3600, true, WHY_AWAKE, 0, 0);
    CHECK(f.first == first);
    /* ten hours are too short */
    run(3, 4150, 3400, 40);
    rec(3, 3600, true, WHY_AWAKE, 0, 0);
    CHECK(f.first == first);
    /* switched off by PWR, on again: still that battery */
    rec(4, 4150, false, WHY_BOOT, RESET_POWERON, 1);
    CHECK(f.found && f.from == 0);
    /* the power chip lost its power: another battery */
    rec(5, 3900, false, WHY_BOOT, RESET_POWERON, 0);
    CHECK(!f.found && f.from == seq - 1);
    run(5, 3890, 3352, 100);
    rec(5, 3348, false, WHY_EMPTY, 0, 0);
    CHECK(!f.found);
    /* older records do not count when it is known where the battery begins */
    full_run_t g = {.from = 1000000};
    rec_t r = {.seq = 5, .mv = 4150, .why = WHY_SLEEP};
    full_run_add(&g, &r);
    CHECK(!g.t.in_run);
}

static void test_points(void)
{
    /* an hour lit counts as much as a day dark; readings under the lit screen are left out */
    float used = 0;
    rec_t a = {.uptime_s = 0, .boot = 1, .mv = 4100, .why = WHY_SLEEP};
    rec_t b = {.uptime_s = 900, .boot = 1, .mv = 4098, .why = WHY_SLEEP};
    rec_t c = {.uptime_s = 1800, .boot = 1, .mv = 4040, .why = WHY_AWAKE, .flags = FLAG_STATS, .reset = 90};
    CHECK(run_point(NULL, &a, BM_SCREEN_FACTOR, &used) == 4100 && used == 0);
    CHECK(run_point(&a, &b, BM_SCREEN_FACTOR, &used) == 4098 && used == 900);
    CHECK(run_point(&b, &c, BM_SCREEN_FACTOR, &used) == 0 && used == 900 + 900 * BM_SCREEN_FACTOR);
}

int main(void)
{
    test_curve();
    test_capacity();
    test_full_run();
    test_points();
    printf("battery model: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
