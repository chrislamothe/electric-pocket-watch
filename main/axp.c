#include <stdio.h>
#include "axp.h"
#include "board.h"
#include <stdint.h>
#include "i2c_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "axp";

#define AXP_ADDR        0x34
#define AXP_REG_STATUS1 0x00
#define AXP_REG_CHIPID  0x03
#define AXP_REG_BATPCT  0xA4

static i2c_master_dev_handle_t s_axp;

static bool rd(uint8_t reg, uint8_t *v);

bool axp_init(i2c_master_bus_handle_t bus)
{
    s_axp = i2c_dev_add(bus, AXP_ADDR);
    if (!s_axp) {
        return false;
    }
    uint8_t id = 0;
    if (i2c_reg_read(s_axp, AXP_REG_CHIPID, &id, 1) != ESP_OK) {
        ESP_LOGE(TAG, "AXP2101 not answering");
        return false;
    }
    ESP_LOGI(TAG, "AXP2101 chip id reg = 0x%02X (expect 0x4A)", id);
    uint8_t v = 0;
    if (rd(0x30, &v) && !(v & 0x01)) {
        i2c_reg_write(s_axp, 0x30, v | 0x01);              /* battery voltage ADC on */
    }
    if (rd(0x68, &v) && !(v & 0x01)) {
        i2c_reg_write(s_axp, 0x68, v | 0x01);              /* battery detection on */
    }
    if (rd(0x24, &v) && (v & 0x07) != 4) {
        i2c_reg_write(s_axp, 0x24, (uint8_t)((v & 0xF8) | 4)); /* power cut at 3.0 V (2600 + 100*4) */
    }
    vTaskDelay(pdMS_TO_TICKS(20));                          /* first ADC conversion */
    ESP_LOGI(TAG, "battery %d mV (%d%% by voltage), gauge %d%%, charge state %d, charge target %d mV, power cut %d mV",
             axp_battery_mv(), axp_battery_percent(), axp_gauge_percent(), axp_charge_state(),
             axp_charge_target_mv(), axp_shutdown_mv());
    return true;
}

bool axp_vbus_good(void)
{
    uint8_t st = 0;
    if (!s_axp || i2c_reg_read(s_axp, AXP_REG_STATUS1, &st, 1) != ESP_OK) {
        return false;
    }
    return (st & 0x20) != 0;
}

static bool rd(uint8_t reg, uint8_t *v)
{
    return s_axp && i2c_reg_read(s_axp, reg, v, 1) == ESP_OK;
}

static bool battery_present(void)
{
    uint8_t st = 0;
    return rd(AXP_REG_STATUS1, &st) && (st & 0x08);
}

/* 0x34 (high 5 bits) and 0x35 (low 8 bits) are separate registers. Read on their own, the high byte
 * of one conversion can pair with the low byte of the next: a value crossing a 256 mV boundary
 * (3.584, 3.840, 4.096 V) then reads up to 256 mV off, several indicator segments. Read
 * high-low-high and redo the low byte if the high byte moved. (Not a burst read: register
 * auto-increment is not documented for this PMIC.) */
static int vbat_once(void)
{
    uint8_t h1 = 0, l = 0, h2 = 0;
    if (!rd(0x34, &h1) || !rd(0x35, &l) || !rd(0x34, &h2)) {
        return -1;
    }
    if ((h1 & 0x1F) != (h2 & 0x1F) && !rd(0x35, &l)) {
        return -1;
    }
    return ((h2 & 0x1F) << 8) | l;
}

int axp_battery_mv(void)
{
    if (!battery_present()) {
        return -1;
    }
    int v[3];
    for (int i = 0; i < 3; i++) {                           /* median of three: drops one outlier */
        v[i] = vbat_once();
        if (v[i] < 0) {
            return -1;
        }
    }
    int lo = v[0] < v[1] ? v[0] : v[1], hi = v[0] < v[1] ? v[1] : v[0];
    return v[2] < lo ? lo : (v[2] > hi ? hi : v[2]);
}

int axp_gauge_percent(void)
{
    uint8_t pct = 0;
    if (!battery_present() || !rd(AXP_REG_BATPCT, &pct)) {
        return -1;
    }
    return pct > 100 ? 100 : pct;
}

axp_charge_t axp_charge_state(void)
{
    uint8_t st = 0;
    if (!rd(0x01, &st)) {
        return AXP_CHG_UNKNOWN;
    }
    uint8_t v = st >> 5;
    return v <= 2 ? (axp_charge_t)v : AXP_CHG_UNKNOWN;
}

int axp_charge_target_mv(void)
{
    static const int MV[] = {-1, 4000, 4100, 4200, 4350, 4400, -1, -1};
    uint8_t v = 0;
    return rd(0x64, &v) ? MV[v & 0x07] : -1;
}

int axp_shutdown_mv(void)
{
    uint8_t v = 0;
    return rd(0x24, &v) ? 2600 + 100 * (v & 0x07) : -1;
}

bool axp_charger(axp_charger_t *out)
{
    uint8_t s0, s1;
    if (!rd(AXP_REG_STATUS1, &s0) || !rd(0x01, &s1)) {
        return false;
    }
    out->battery = (s0 & 0x08) != 0;
    out->phase = (axp_phase_t)((s1 & 0x07) > AXP_PH_STOPPED ? AXP_PH_STOPPED : s1 & 0x07);
    out->idle = s1 >> 5 == 0;
    out->held = (s0 & 0x03) != 0 || (s1 & 0x08) != 0;       /* current limit, thermal regulation; VINDPM */
    return true;
}

int axp_charge_current_ma(void)
{
    uint8_t v = 0;
    if (!rd(0x62, &v)) {
        return -1;
    }
    v &= 0x1F;
    return v <= 8 ? 25 * v : 200 + 100 * (v - 8);
}

int axp_termination_ma(void)
{
    uint8_t v = 0;
    return rd(0x63, &v) ? 25 * (v & 0x0F) : -1;
}

/* Screen-off (light-load) voltage against charge left: the board's own battery, or the curve that battery.c
 * learned from the last full run. 0 % is where the watch switches itself off. */
static bm_curve_t s_curves[2] = {BOARD_BATTERY_CURVE};
static volatile int s_curve;

void axp_set_curve(const bm_curve_t *c)         /* read by other tasks meanwhile: fill the spare one, then switch */
{
    s_curves[!s_curve] = *c;
    s_curve = !s_curve;
}

int axp_mv_to_percent(int mv) { return bm_percent(&s_curves[s_curve], mv); }

int axp_battery_percent(void)
{
    int mv = axp_battery_mv();
    return mv > 0 ? axp_mv_to_percent(mv) : -1;
}

void axp_configure_power_key(void)
{
    uint8_t en = 0, lvl = 0;
    if (!s_axp || i2c_reg_read(s_axp, 0x22, &en, 1) != ESP_OK || i2c_reg_read(s_axp, 0x27, &lvl, 1) != ESP_OK) {
        return;
    }
    uint8_t en_new = (uint8_t)((en | 0x02) & ~0x01);        /* long press shuts down, not restart */
    uint8_t lvl_new = (uint8_t)((lvl & 0xF3) | (1 << 2));   /* 6 s */
    if (en_new != en) {
        i2c_reg_write(s_axp, 0x22, en_new);
    }
    if (lvl_new != lvl) {
        i2c_reg_write(s_axp, 0x27, lvl_new);
    }
    i2c_reg_read(s_axp, 0x22, &en, 1);
    i2c_reg_read(s_axp, 0x27, &lvl, 1);
    ESP_LOGI(TAG, "power key: 0x22=%02X 0x27=%02X (hold PWR %d s to power off)", en, lvl, 4 + 2 * ((lvl >> 2) & 3));
}

/* PMIC interrupts. Nothing in the firmware uses the AXP2101 IRQ output (0.16.5: PWR no longer wakes
 * the watch, so the 1.75 power-key latch is gone). The power-on enables (0x40-0x42) leave many
 * sources armed; an enabled status bit (0x48-0x4A, write 1 to clear) that is never cleared holds the
 * open-drain IRQ line low for as long as it stays set. The line is routed only on the 1.75 / 1.75-B
 * (TCA9554 P5), so this matters there at most; disabling every source and clearing the status keeps
 * it released on every board. Register map per XPowersLib (INTEN1-3 0x40-0x42, INTSTS1-3 0x48-0x4A). */
void axp_irq_quiet(void)
{
    if (!s_axp) {
        return;
    }
    uint8_t st[3] = {0};
    for (int i = 0; i < 3; i++) {
        rd((uint8_t)(0x48 + i), &st[i]);
    }
    ESP_LOGI(TAG, "IRQ status at boot: 48=%02X 49=%02X 4A=%02X", st[0], st[1], st[2]);
    for (int i = 0; i < 3; i++) {
        i2c_reg_write(s_axp, (uint8_t)(0x40 + i), 0x00);
        i2c_reg_write(s_axp, (uint8_t)(0x48 + i), 0xFF);
    }
}

static int s_rest_mv = -1;
static volatile int s_rest_limit = -1, s_charge_pct = -1;

void axp_set_rest_limit(int pct) { s_rest_limit = pct; }
void axp_set_charge_percent(int pct) { s_charge_pct = pct; }

void axp_rest_update(void)
{
    int mv = axp_battery_mv();
    if (mv > 0) {
        s_rest_mv = mv;
    }
}

void axp_rest_set_loaded(int mv)
{
    if (mv > 0) {
        s_rest_mv = mv + AXP_SCREEN_SAG_MV;
    }
}

int axp_rest_mv(void)
{
    return s_rest_mv > 0 ? s_rest_mv : axp_battery_mv();
}

int axp_rest_percent(void)
{
    int mv = axp_rest_mv(), lim = s_rest_limit;
    int pct = mv > 0 ? axp_mv_to_percent(mv) : -1;
    return lim >= 0 && pct > lim ? lim : pct;
}

int axp_display_percent(bool *charging)
{
    bool usb = axp_vbus_good();
    axp_charge_t cs = usb ? axp_charge_state() : AXP_CHG_DISCHARGING;
    if (charging) {
        *charging = cs == AXP_CHG_CHARGING;
    }
    int pct = s_charge_pct;
    if (usb && battery_present()) {
        if (pct >= 0) {
            return pct;
        }
        if (cs == AXP_CHG_STANDBY) {
            return 100;
        }
        if (cs == AXP_CHG_CHARGING && (pct = axp_gauge_percent()) >= 0) {
            return pct;
        }
    }
    return axp_rest_percent();
}

int axp_power_on_source(void)
{
    uint8_t v = 0;
    return rd(0x20, &v) ? v : -1;
}

int axp_power_off_source(void)
{
    uint8_t v = 0;
    return rd(0x21, &v) ? v : -1;
}

void axp_power_off(void)
{
    uint8_t v = 0;
    if (rd(0x10, &v)) {
        i2c_reg_write(s_axp, 0x10, v | 0x01);              /* software power-off */
    }
}

/* AXP2101 die temperature (ADC channel enable 0x30 bit 4; result 0x3C[5:0]:0x3D; degC =
 * 22 + (7274 - raw) / 20, XPowersLib). Tenths of a degree; INT16_MIN if unreadable.
 * The PMIC's own die, near but not inside the ESP32: a coarse ambient proxy. */
int16_t axp_die_temp_c10(void)
{
    uint8_t en = 0, h = 0, l = 0, h2 = 0;
    if (!rd(0x30, &en)) {
        return INT16_MIN;
    }
    if (!(en & 0x10)) {
        i2c_reg_write(s_axp, 0x30, en | 0x10);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    bool ok = rd(0x3C, &h) && rd(0x3D, &l) && rd(0x3C, &h2);
    if (ok && h != h2) {                                    /* between two conversions, as in vbat_once() */
        ok = rd(0x3D, &l);
    }
    if (!(en & 0x10)) {
        i2c_reg_write(s_axp, 0x30, en);                     /* off again: nothing else needs it */
    }
    int raw = ((h2 & 0x3F) << 8) | l;
    int c10 = 220 + (7274 - raw) / 2;
    return ok && c10 > -400 && c10 < 1250 ? (int16_t)c10 : INT16_MIN;
}

/* Charger settings are written at every boot, so a PMIC that lost power (it then starts from its own
 * defaults; the 2.06 did on Dec 10) charges the same as one still holding Waveshare's factory values.
 *   REG63H termination: 25 mA, enabled (bit 4 enable, bits 3:0 = 25 mA x N), the factory value. The
 *          chip default, 125 mA, ends the charge early on the 2.06's small cell: it came off the
 *          charger at 4.06-4.09 V instead of 4.13-4.15 V.
 *   REG62H charge current: BOARD_CHARGE_ICC where the board sets it (bits 4:0, AXP2101 datasheet:
 *          8 = 200 mA, 10 = 400 mA); otherwise left as found. */
void axp_configure_charger(void)
{
    uint8_t v;
    if (!s_axp) {
        return;
    }
    if (rd(0x63, &v)) {
        uint8_t want = (uint8_t)((v & 0xE0) | 0x10 | 0x01);
        if (v != want) {
            i2c_reg_write(s_axp, 0x63, want);
        }
        ESP_LOGI(TAG, "charge termination: 0x63=%02X -> %02X (25 mA)", v, want);
    }
#ifdef BOARD_CHARGE_ICC
    if (rd(0x62, &v)) {
        uint8_t want = (uint8_t)((v & 0xE0) | (BOARD_CHARGE_ICC & 0x1F));
        if (v != want) {
            i2c_reg_write(s_axp, 0x62, want);
        }
        ESP_LOGI(TAG, "charge current: 0x62=%02X -> %02X", v, want);
    }
#endif
}

/* Power-path, regulator enables and output voltages, IRQ enables, raw (AXP2101 register map):
 * 0x00-0x01 status, 0x10 common config, 0x18 charger, 0x80 DCDC enables, 0x82-0x86 DCDC voltages,
 * 0x90-0x91 LDO enables, 0x92-0x9A LDO voltages, 0x40-0x42 IRQ enables, 0x30 ADC enables, 0x69 CHGLED,
 * 0x81 DCDC mode (bits 2-5 = DCDC1-4 forced PWM, 0 = auto PWM/PFM; AXP2101 datasheet REG81H). To
 * compare boards: which rails are on, and how, while the watch sleeps. */
void axp_dump(void)
{
    /* 0x61-0x64: precharge, constant charge current, termination current, charge voltage (see
     * axp_configure_charger); with the charge current, the charge curve in BATTLOG bounds the
     * battery capacity. */
    static const uint8_t regs[] = {0x00, 0x01, 0x10, 0x18, 0x30, 0x40, 0x41, 0x42, 0x48, 0x49, 0x4A, 0x61, 0x62, 0x63, 0x64,
                                   0x69, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x90, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96,
                                   0x97, 0x98, 0x99, 0x9A};
    printf("SYSTEM,axp");
    for (size_t i = 0; i < sizeof(regs); i++) {
        uint8_t v = 0;
        if (rd(regs[i], &v)) {
            printf(",%02X=%02X", regs[i], v);
        } else {
            printf(",%02X=--", regs[i]);
        }
    }
    printf("\n");
}
