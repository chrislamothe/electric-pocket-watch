#include "clock_model.h"

#include <string.h>

uint32_t cm_hash(const void *data, size_t len, uint32_t seed)
{
    const uint8_t *p = data;
    uint32_t h = seed ? seed : 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t cal_check(const cm_cal_t *c)
{
    cm_cal_t t = *c;
    t.check = 0;
    return cm_hash(&t, sizeof(t), 0x5EA1u);
}

void cm_cal_seal(cm_cal_t *c)
{
    c->version = CM_CAL_VERSION;
    c->check = cal_check(c);
}

bool cm_cal_valid(const cm_cal_t *c)
{
    return c->version == CM_CAL_VERSION && c->check == cal_check(c) && c->state >= CM_CAL_CANDIDATE &&
           c->state <= CM_CAL_QUALIFIED && c->err_ppb > -CM_MAX_ERR_PPB && c->err_ppb < CM_MAX_ERR_PPB &&
           c->sd_ppb >= CM_MIN_SD_PPB && c->sd_ppb <= CM_MAX_SD_PPB;
}

/* Floor division for a positive divisor. */
static int64_t fdiv(int64_t a, int64_t b, int64_t *r)
{
    int64_t q = a / b, m = a % b;
    if (m < 0) {
        q--;
        m += b;
    }
    *r = m;
    return q;
}

static int64_t ceil_div_pos(int64_t a, int64_t b)
{
    return a <= 0 ? 0 : (a + b - 1) / b;
}

/* T - B = -B * e / (1e9 + e). B is split so that B * |e| stays within int64 (|e| < 1e8). */
int64_t cm_sleep_correction_us(int64_t bridged_us, int32_t err_ppb, int64_t *rem)
{
    if (bridged_us <= 0 || err_ppb == 0) {
        return 0;
    }
    if (err_ppb >= CM_MAX_ERR_PPB) {
        err_ppb = CM_MAX_ERR_PPB - 1;
    } else if (err_ppb <= -CM_MAX_ERR_PPB) {
        err_ppb = -CM_MAX_ERR_PPB + 1;
    }
    const int64_t den = CM_PPB + err_ppb;
    const int64_t chunk = 1LL << 36;                 /* 19 h: chunk * 1e8 < 2^63 */
    int64_t total = 0;
    while (bridged_us > 0) {
        int64_t b = bridged_us > chunk ? chunk : bridged_us;
        bridged_us -= b;
        int64_t r;
        total += fdiv(-b * (int64_t)err_ppb + *rem, den, &r);
        *rem = r;
    }
    return total;
}

int64_t cm_sleep_unc_us(int64_t bridged_us, int32_t sd_ppb)
{
    if (bridged_us <= 0 || sd_ppb <= 0) {
        return 0;
    }
    /* 2 * sd * B / 1e9, without overflow for B up to 2^36 per step. */
    const int64_t chunk = 1LL << 36;
    int64_t u = 0;
    while (bridged_us > 0) {
        int64_t b = bridged_us > chunk ? chunk : bridged_us;
        bridged_us -= b;
        u += ceil_div_pos(b * 2 * (int64_t)sd_ppb, CM_PPB);
    }
    return u;
}

int64_t cm_elapsed_unc_us(int64_t elapsed_us)
{
    return elapsed_us <= 0 ? 0 : ceil_div_pos(elapsed_us * CM_AWAKE_PPB / 1000, CM_PPB / 1000);
}

int64_t cm_predicted_err_us(const cm_obs_t *o, int32_t err_ppb)
{
    int64_t rem = 0;
    return -cm_sleep_correction_us(o->sleep_us, err_ppb, &rem);   /* B - T */
}

static int64_t bound_us(const cm_obs_t *o, int32_t sd_ppb)
{
    return cm_sleep_unc_us(o->sleep_us, sd_ppb) + cm_elapsed_unc_us(o->awake_us) + o->ref_unc_us;
}

static bool usable(const cm_obs_t *o, uint32_t fp)
{
    return o->fingerprint == fp && o->sleep_us >= CM_MIN_OBS_SLEEP_US &&
           o->ref_unc_us <= o->sleep_us / (CM_PPB / CM_MAX_OBS_NOISE_PPB);
}

bool cm_plausible(const cm_obs_t *o, int32_t err_ppb)
{
    int64_t r = o->raw_err_us - cm_predicted_err_us(o, err_ppb);
    return (r < 0 ? -r : r) <= o->sleep_us / (CM_PPB / CM_MAX_OFF_PPB) + o->ref_unc_us;
}

cm_val_t cm_validate(const cm_cal_t *c, const cm_obs_t *o)
{
    if (!usable(o, c->fingerprint)) {
        return CM_VAL_SKIP;
    }
    int64_t resid = o->raw_err_us - cm_predicted_err_us(o, c->err_ppb);
    if (resid < 0) {
        resid = -resid;
    }
    return resid <= bound_us(o, c->sd_ppb) ? CM_VAL_PASS : CM_VAL_FAIL;
}

bool cm_cal_note(cm_cal_t *c, cm_val_t v)
{
    cm_cal_t before = *c;
    if (v == CM_VAL_PASS) {
        if (c->passes < 0xFFFF) {
            c->passes++;
        }
        if (c->passes >= CM_QUALIFY_PASSES) {
            c->state = CM_CAL_QUALIFIED;
        }
    } else if (v == CM_VAL_FAIL) {
        c->passes = 0;
        c->state = CM_CAL_CANDIDATE;
    }
    return memcmp(&before, c, sizeof(*c)) != 0;
}

bool cm_fit(const cm_obs_t *obs, int n, uint32_t fp, int32_t *err_ppb, int32_t *sd_ppb)
{
    double w = 0, sum = 0;
    double rate[CM_FIT_MAX_OBS], wt[CM_FIT_MAX_OBS];
    int k = 0;
    for (int i = n - 1; i >= 0 && k < CM_FIT_MAX_OBS; i--) {
        if (!usable(&obs[i], fp)) {
            continue;
        }
        double s = (double)obs[i].sleep_us;
        /* raw = B e / (1 + e)  =>  e = raw / (B - raw) */
        double e = (double)obs[i].raw_err_us / (s - (double)obs[i].raw_err_us);
        rate[k] = e * 1e9;
        wt[k] = s;
        sum += rate[k] * s;
        w += s;
        k++;
    }
    if (k < 1 || w <= 0) {
        return false;
    }
    double mean = sum / w, var = 0;
    for (int i = 0; i < k; i++) {
        var += wt[i] * (rate[i] - mean) * (rate[i] - mean);
    }
    var /= w;
    double sd = 0;
    if (var > 0) {
        /* square root by Newton's method: no libm needed by this module */
        sd = var > 1 ? var : 1;
        for (int i = 0; i < 60; i++) {
            sd = 0.5 * (sd + var / sd);
        }
    }
    if (mean <= -CM_MAX_ERR_PPB || mean >= CM_MAX_ERR_PPB) {
        return false;
    }
    if (k < 2) {
        sd = CM_FIT_ONE_SD_PPB;
    }
    if (sd < CM_FIT_MIN_SD_PPB) {
        sd = CM_FIT_MIN_SD_PPB;
    }
    if (sd > CM_MAX_SD_PPB) {
        sd = CM_MAX_SD_PPB;
    }
    *err_ppb = (int32_t)(mean < 0 ? mean - 0.5 : mean + 0.5);
    *sd_ppb = (int32_t)(sd + 0.5);
    return true;
}

static int64_t abs_resid(const cm_obs_t *o, int32_t err_ppb)
{
    int64_t r = o->raw_err_us - cm_predicted_err_us(o, err_ppb);
    return r < 0 ? -r : r;
}

bool cm_promote(const cm_cal_t *cur, const cm_obs_t *obs, int n, cm_cal_t *out)
{
    if (n < 2 || !usable(&obs[n - 1], cur->fingerprint)) {
        return false;
    }
    int32_t e, sd;
    if (!cm_fit(obs, n - 1, cur->fingerprint, &e, &sd)) {
        return false;
    }
    const cm_obs_t *h = &obs[n - 1];
    int64_t miss = abs_resid(h, cur->err_ppb);
    if (miss <= h->ref_unc_us || abs_resid(h, e) >= miss) {
        return false;
    }
    cm_cal_t c = {
        .state = CM_CAL_CANDIDATE,
        .fingerprint = cur->fingerprint,
        .err_ppb = e,
        .sd_ppb = sd,
        .source = CM_CAL_SRC_FITTED,
    };
    if (cm_validate(&c, h) == CM_VAL_PASS) {
        bool q = cur->state == CM_CAL_QUALIFIED;    /* better than a record that has earned it */
        c.passes = q ? CM_QUALIFY_PASSES : 1;
        c.state = q ? CM_CAL_QUALIFIED : CM_CAL_CANDIDATE;
        cm_fit(obs, n, cur->fingerprint, &c.err_ppb, &c.sd_ppb);
    }
    cm_cal_seal(&c);
    *out = c;
    return true;
}

bool cm_degraded(bool unc_known, int64_t unc_us)
{
    return !unc_known || unc_us > CM_DEGRADED_US;
}

/* ---------------------------------------------------------------- RTC trim */

static double sqrt_pos(double v)
{
    if (v <= 0) {
        return 0;
    }
    double r = v > 1 ? v : 1;
    for (int i = 0; i < 80; i++) {
        r = 0.5 * (r + v / r);
    }
    return r;
}

/* Long enough to say something, at a known code (without_trim: only at code 0). */
static bool rtc_usable(const cm_rtc_obs_t *o, bool without_trim)
{
    return o->span_s >= CM_RTC_MIN_SPAN_S &&
           (without_trim ? o->code == 0 : o->code >= CM_RTC_CODE_MIN && o->code <= CM_RTC_CODE_MAX);
}

static double rtc_seen(const cm_rtc_obs_t *o)       /* ppb, as it ran with the trim in effect */
{
    return (double)o->err_us * 1000.0 / (double)o->span_s;
}

static double dist(double a, double b) { return a > b ? a - b : b - a; }

static double rtc_own(const cm_rtc_obs_t *o)        /* ppb, without the trim, if the chip follows it */
{
    return rtc_seen(o) + (double)o->code * CM_RTC_STEP_PPB;
}

static double rtc_median(const double *v, int n)
{
    double s[CM_RTC_FIT_MAX];
    for (int i = 0; i < n; i++) {                   /* insertion sort of a copy */
        int j = i - 1;
        while (j >= 0 && s[j] > v[i]) {
            s[j + 1] = s[j];
            j--;
        }
        s[j + 1] = v[i];
    }
    return n % 2 ? s[n / 2] : 0.5 * (s[n / 2 - 1] + s[n / 2]);
}

static bool rtc_fit(const cm_rtc_obs_t *obs, int n, int since, bool without_trim, int32_t *rate_ppb, int32_t *sd_ppb,
                    int *used)
{
    double rate[CM_RTC_FIT_MAX], span[CM_RTC_FIT_MAX];
    int k = 0, valid = 0;                           /* newest first; the first `valid` ones are from obs[since..) */
    for (int i = n - 1; i >= 0 && k < CM_RTC_FIT_MAX; i--) {
        const cm_rtc_obs_t *o = &obs[i];
        if (!rtc_usable(o, without_trim)) {
            continue;
        }
        double r = rtc_own(o);
        if (r <= -CM_RTC_MAX_PPB || r >= CM_RTC_MAX_PPB) {
            continue;
        }
        rate[k] = r;
        span[k] = (double)o->span_s;
        k++;
        valid += i >= since;
    }
    if (k < 2 || valid < 1) {
        return false;
    }
    double center = rate[0], w = 0;
    int near = 0, near_valid = 0;
    for (int i = 0; i < k; i++) {
        if (dist(rate[i], center) <= CM_RTC_OUTLIER_PPB) {
            near++;
            near_valid += i < valid;
            w += span[i];
        }
    }
    /* Does the newest one say which rate holds now? If the one before it agrees, or most of them do: two that lost
     * about the same time, weeks apart, are no rate. */
    bool now = valid < 2 ? near >= 2 : dist(rate[1], center) <= CM_RTC_OUTLIER_PPB || 2 * near_valid > valid;
    if (!now || w < (double)CM_RTC_MIN_TOTAL_S) {
        k = valid;
        if (k < 2) {
            return false;
        }
        center = rtc_median(rate, k);
    }
    double sum = 0, sq = 0;
    int kept = 0;
    w = 0;
    for (int i = 0; i < k; i++) {
        if (dist(rate[i], center) <= CM_RTC_OUTLIER_PPB) {
            sum += rate[i] * span[i];
            w += span[i];
            kept++;
        }
    }
    if (kept < 2 || w < (double)CM_RTC_MIN_TOTAL_S) {
        return false;
    }
    double mean = sum / w;
    for (int i = 0; i < k; i++) {
        if (dist(rate[i], center) <= CM_RTC_OUTLIER_PPB) {
            sq += span[i] * (rate[i] - mean) * (rate[i] - mean);
        }
    }
    *rate_ppb = (int32_t)(mean < 0 ? mean - 0.5 : mean + 0.5);
    *sd_ppb = (int32_t)(sqrt_pos(sq / w) + 0.5);
    if (used) {
        *used = kept;
    }
    return true;
}

bool cm_rtc_fit(const cm_rtc_obs_t *obs, int n, int since, int32_t *rate_ppb, int32_t *sd_ppb, int *used)
{
    return rtc_fit(obs, n, since, false, rate_ppb, sd_ppb, used);
}

bool cm_rtc_follows(const cm_rtc_obs_t *obs, int n)
{
    int good = 0, bad = 0, checks = 0;
    for (int i = n - 1; i > 0; i--) {
        if (!rtc_usable(&obs[i], false)) {
            continue;
        }
        int near = 0;
        for (int j = i - 1; j >= 0 && near < CM_RTC_NEAR && obs[j].run == obs[i].run; j--) {
            if (!rtc_usable(&obs[j], false)) {
                continue;
            }
            double expect = (double)(obs[j].code - obs[i].code) * CM_RTC_STEP_PPB;     /* a larger code: slower */
            if (dist(expect, 0) < CM_RTC_JUDGE_PPB) {
                continue;
            }
            double part = (rtc_seen(&obs[i]) - rtc_seen(&obs[j])) / expect;            /* 1 = as documented */
            if (dist(part, 0) > 1.6) {
                continue;                       /* no trim does that, not even one that works backwards: lost time */
            }
            near++;
            if (part > 0.5) {
                good++;
            } else {
                bad++;
            }
        }
        checks += near > 0;
    }
    return checks < 2 || bad < 3 * good;
}

cm_rtc_state_t cm_rtc_judge(const cm_rtc_obs_t *obs, int n, int since)
{
    cm_rtc_state_t s = {.follows = cm_rtc_follows(obs + since, n - since)};
    s.ok = rtc_fit(obs, n, since, !s.follows, &s.rate_ppb, &s.sd_ppb, &s.used);
    for (int i = n - 1; s.ok && i >= 0; i--) {
        if (rtc_usable(&obs[i], false)) {
            double r = rtc_own(&obs[i]), seen = rtc_seen(&obs[i]);
            if (!s.follows && dist(seen, 0) > dist(r, 0)) {
                r = seen;                       /* it does not follow: what the code did is anyone's guess */
            }
            s.newest_ok = dist(r, s.rate_ppb) <= CM_RTC_OUTLIER_PPB;
            s.newest_ppb = r > CM_RTC_MAX_PPB ? CM_RTC_MAX_PPB : r < -CM_RTC_MAX_PPB ? -CM_RTC_MAX_PPB : (int32_t)r;
            break;
        }
    }
    s.code = s.ok && s.follows ? cm_rtc_code(s.rate_ppb) : 0;
    return s;
}

int cm_rtc_code(int32_t rate_ppb)
{
    int64_t r = rate_ppb;
    int64_t c = r >= 0 ? (r + CM_RTC_STEP_PPB / 2) / CM_RTC_STEP_PPB : -((-r + CM_RTC_STEP_PPB / 2) / CM_RTC_STEP_PPB);
    if (c < CM_RTC_CODE_MIN) {
        c = CM_RTC_CODE_MIN;
    }
    if (c > CM_RTC_CODE_MAX) {
        c = CM_RTC_CODE_MAX;
    }
    return (int)c;
}

int32_t cm_rtc_bound_ppb(bool fitted, int32_t rate_ppb, int32_t sd_ppb, int code)
{
    if (!fitted) {
        return CM_RTC_UNTRIMMED_PPB;
    }
    int64_t resid = (int64_t)rate_ppb - (int64_t)code * CM_RTC_STEP_PPB;
    if (resid < 0) {
        resid = -resid;
    }
    int64_t sd2 = 2LL * sd_ppb;
    int64_t b = resid + (sd2 > CM_RTC_MIN_BOUND_PPB ? sd2 : CM_RTC_MIN_BOUND_PPB);
    if (b > CM_RTC_MAX_PPB) {
        b = CM_RTC_MAX_PPB;
    }
    return (int32_t)b;
}

int32_t cm_rtc_state_bound_ppb(const cm_rtc_state_t *s, int code)
{
    int32_t b = cm_rtc_bound_ppb(s->ok, s->rate_ppb, s->sd_ppb, code);
    int32_t newest = s->ok && !s->newest_ok ? cm_rtc_bound_ppb(true, s->newest_ppb, s->sd_ppb, code) : 0;
    return b > newest ? b : newest;
}
