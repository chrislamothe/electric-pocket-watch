#include "battery_model.h"

#include <math.h>
#include <stddef.h>

int bm_percent(const bm_curve_t *c, int mv)
{
    if (mv <= c->mv[0]) {
        return 0;
    }
    for (int i = 1; i < BM_POINTS; i++) {
        if (mv < c->mv[i]) {
            return 10 * (i - 1) + 10 * (mv - c->mv[i - 1]) / (c->mv[i] - c->mv[i - 1]);
        }
    }
    return 100;
}

bool bm_curve_ok(const bm_curve_t *c)
{
    for (int i = 1; i < BM_POINTS; i++) {
        if (c->mv[i] <= c->mv[i - 1]) {
            return false;
        }
    }
    return c->mv[0] >= 3000 && c->mv[BM_POINTS - 1] <= 4400;
}

/* Mean rest voltage of the points around `used`; 0 if there is none. */
static float mv_at(const bm_point_t *p, int n, float used, float half)
{
    float sum = 0;
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (p[i].mv && fabsf(p[i].used - used) <= half) {
            sum += p[i].mv;
            k++;
        }
    }
    return k ? sum / k : 0;
}

bool bm_curve_from_run(const bm_point_t *p, int n, bm_curve_t *out)
{
    int rest = 0;
    for (int i = 0; i < n; i++) {
        rest += p[i].mv != 0;
    }
    if (rest < 40 || p[n - 1].used <= 0) {
        return false;
    }
    float total = p[n - 1].used;
    for (int k = 0; k < BM_POINTS; k++) {
        /* The ends are read 1 % inside: straight off the charger the cell still settles, and the last
         * percent falls off a cliff. */
        float used = total * (k == 0 ? 0.995f : k == BM_POINTS - 1 ? 0.01f : 1 - k / 10.0f);
        float mv = 0;
        for (float half = total * 0.005f; mv == 0 && half < total * 0.05f; half *= 2) {
            mv = mv_at(p, n, used, half);
        }
        if (mv == 0) {
            return false;                       /* a stretch without a rest reading */
        }
        out->mv[k] = (int16_t)lroundf(mv);
        if (k && out->mv[k] < out->mv[k - 1] + 2) {
            out->mv[k] = (int16_t)(out->mv[k - 1] + 2);         /* a plateau: keep it rising */
        }
    }
    return bm_curve_ok(out) && out->mv[BM_POINTS - 1] - out->mv[0] > 400;
}

int bm_capacity(const bm_charge_t *c)
{
    uint32_t t = c->cc_s + c->cv_s;
    if (c->start_pct < 0 || c->start_pct > BM_START_MAX_PCT || c->icc_ma <= 0 || c->iterm_ma <= 0 || !c->cc_s ||
        c->held_s > t / 20) {
        return 0;
    }
    float mas = (float)c->icc_ma * c->cc_s;
    if (c->icc_ma > c->iterm_ma) {              /* the current falls exponentially from icc to iterm */
        mas += (c->icc_ma - c->iterm_ma) * (float)c->cv_s / logf((float)c->icc_ma / c->iterm_ma);
    }
    float mah = mas / 3600 * 100 / (100 - c->start_pct);
    return mah >= 40 && mah <= 5000 ? (int)lroundf(mah) : 0;
}
