#include "raillab.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "axp.h"
#include "board.h"
#include "evlog.h"
#include "lowpower.h"
#include "parked.h"

static const char *TAG = "raillab";

#define BLOCK_US      (45LL * 60 * 1000000)
#define REG_DC        0x80               /* DC_ONOFF_DVM_CTRL: bit n = DCDC(n+1) */
#define REG_LDO0      0x90               /* LDO_ONOFF_CTRL0: ALDO1-4, BLDO1-2, CPUSLDO, DLDO1 */
#define REG_LDO1      0x91               /* LDO_ONOFF_CTRL1: bit0 DLDO2 */
#define MAX_REC       32

typedef struct {
    const char *name;
    uint8_t reg, bit;                    /* reg 0: baseline, nothing cut */
} rail_t;

/* XPowersLib (XPowersAXP2101.hpp): enableDC2..4 = 0x80 bits 1..3, enableALDO1..DLDO1 = 0x90 bits
 * 0..7, enableDLDO2 = 0x91 bit 0. DCDC1 (VCC3V3: ESP32, flash, PSRAM) is never switched. */
static const rail_t RAILS[] = {
    {"DCDC2", REG_DC, 1}, {"DCDC3", REG_DC, 2}, {"DCDC4", REG_DC, 3},
    {"ALDO1", REG_LDO0, 0}, {"ALDO2", REG_LDO0, 1}, {"ALDO3", REG_LDO0, 2}, {"ALDO4", REG_LDO0, 3},
    {"BLDO1", REG_LDO0, 4}, {"BLDO2", REG_LDO0, 5}, {"CPUSLDO", REG_LDO0, 6}, {"DLDO1", REG_LDO0, 7},
    {"DLDO2", REG_LDO1, 0},
};
#define NRAILS ((int)(sizeof(RAILS) / sizeof(RAILS[0])))
#define NBLOCKS (2 * NRAILS + 1)        /* base, rail, base, rail, ..., base */

static const rail_t BASE = {"base", 0, 0};

static const rail_t *block_rail(int b)
{
    return (b & 1) ? &RAILS[b / 2] : &BASE;
}

typedef struct {
    uint8_t block;
    uint8_t panel_ok;                    /* 1 = panel woke cleanly at every wake in the block */
    int16_t mv0, mv1;
    int8_t g0, g1;
    uint16_t minutes;
    uint16_t screen_on_s;
    uint16_t asleep_pm;                  /* per mille of screen-off time asleep */
} rec_t;

static i2c_master_bus_handle_t s_bus;
static nvs_handle_t s_nvs;
static bool s_active;
static int s_block;
static int64_t s_t0, s_off0, s_sleep0;
static int16_t s_mv0;
static int8_t s_g0;
static uint32_t s_wakefail0;
static bool s_cut;                       /* the block's output is off right now */
static uint8_t s_orig[3];                /* 0x80, 0x90, 0x91 as found at boot */
static bool s_have_orig;
static rec_t s_rec[MAX_REC];
static int s_nrec;
static char s_status[64];

bool raillab_supported(void)
{
    return strcmp(BOARD_ID, "206") == 0;
}

bool raillab_active(void)
{
    return s_active;
}

static int16_t mv_avg(void)
{
    int sum = 0, n = 0;
    for (int i = 0; i < 4; i++) {
        int v = axp_battery_mv();
        if (v > 0) {
            sum += v;
            n++;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return n ? (int16_t)(sum / n) : -1;
}

static int orig_index(uint8_t reg)
{
    return reg == REG_DC ? 0 : reg == REG_LDO0 ? 1 : 2;
}

/* Every output back as it was at boot; the chips on a switched output come back in their power-on
 * state, so park them again. */
static void restore_all(void)
{
    if (!s_have_orig) {
        return;
    }
    axp_reg_set(REG_DC, s_orig[0]);
    axp_reg_set(REG_LDO0, s_orig[1]);
    axp_reg_set(REG_LDO1, s_orig[2]);
    if (s_cut) {
        vTaskDelay(pdMS_TO_TICKS(30));                /* supplies settle before anything talks */
        if (s_bus) {
            parked_init(s_bus);
        }
    }
    s_cut = false;
}

static void apply_cut(void)
{
    const rail_t *r = block_rail(s_block);
    if (!r->reg || !s_have_orig) {
        return;
    }
    uint8_t v = s_orig[orig_index(r->reg)] & (uint8_t)~(1u << r->bit);
    if (axp_reg_set(r->reg, v)) {
        s_cut = true;
    } else {
        ESP_LOGW(TAG, "could not switch %s off", r->name);
    }
}

static void save(void)
{
    if (!s_nvs) {
        return;
    }
    nvs_set_u8(s_nvs, "on", s_active);
    nvs_set_i32(s_nvs, "blk", s_block);
    nvs_set_i32(s_nvs, "n", s_nrec);
    nvs_set_blob(s_nvs, "rec", s_rec, sizeof(s_rec));
    nvs_commit(s_nvs);
}

static void begin_block(void)
{
    s_t0 = esp_timer_get_time();
    lowpower_totals(&s_off0, &s_sleep0);
    s_mv0 = mv_avg();
    s_g0 = (int8_t)axp_gauge_percent();
    s_wakefail0 = lowpower_wake_failures();
    snprintf(s_status, sizeof(s_status), "Rail test: block %d of %d (%s)", s_block + 1, NBLOCKS,
             block_rail(s_block)->name);
    evlog_add("rl_blk", block_rail(s_block)->name, s_block, s_mv0);
    ESP_LOGI(TAG, "%s, battery %d mV", s_status, s_mv0);
}

static void end_block(void)
{
    int64_t now = esp_timer_get_time(), off, slept;
    lowpower_totals(&off, &slept);
    int64_t d_off = off - s_off0, d_t = now - s_t0;
    rec_t r = {
        .block = (uint8_t)s_block,
        .panel_ok = lowpower_wake_failures() == s_wakefail0,
        .mv0 = s_mv0,
        .mv1 = mv_avg(),
        .g0 = s_g0,
        .g1 = (int8_t)axp_gauge_percent(),
        .minutes = (uint16_t)(d_t / 60000000),
        .screen_on_s = (uint16_t)((d_t - d_off) / 1000000),
        .asleep_pm = d_off > 0 ? (uint16_t)(1000 * (slept - s_sleep0) / d_off) : 0,
    };
    if (s_nrec < MAX_REC) {
        s_rec[s_nrec++] = r;
    }
    ESP_LOGI(TAG, "block %d (%s): %d -> %d mV in %u min", s_block, block_rail(s_block)->name, r.mv0, r.mv1,
             r.minutes);
}

static bool read_orig(void)
{
    if (!s_have_orig) {
        s_have_orig = axp_reg_get(REG_DC, &s_orig[0]) && axp_reg_get(REG_LDO0, &s_orig[1]) &&
                      axp_reg_get(REG_LDO1, &s_orig[2]);
    }
    return s_have_orig;
}

void raillab_init(i2c_master_bus_handle_t bus)
{
    s_bus = bus;
    if (!raillab_supported()) {
        return;
    }
    read_orig();
    if (nvs_open("raillab", NVS_READWRITE, &s_nvs) != ESP_OK) {
        s_nvs = 0;
        return;
    }
    uint8_t on = 0;
    int32_t blk = 0, n = 0;
    size_t len = sizeof(s_rec);
    nvs_get_u8(s_nvs, "on", &on);
    nvs_get_i32(s_nvs, "blk", &blk);
    if (nvs_get_i32(s_nvs, "n", &n) == ESP_OK && n >= 0 && n <= MAX_REC &&
        nvs_get_blob(s_nvs, "rec", s_rec, &len) == ESP_OK) {
        s_nrec = (int)n;
    }
    if (on && s_have_orig && blk >= 0 && blk < NBLOCKS) {
        s_active = true;                              /* a restart repeats the interrupted block */
        s_block = (int)blk;
        begin_block();
    }
    if (!s_active) {
        snprintf(s_status, sizeof(s_status), s_nrec ? "Rail test: done (%d blocks)" : "Rail test: not run",
                 s_nrec);
    }
}

bool raillab_start(void)
{
    if (!raillab_supported()) {
        return false;
    }
    if (!read_orig()) {
        snprintf(s_status, sizeof(s_status), "Rail test: power chip not readable");
        ESP_LOGE(TAG, "%s", s_status);
        return false;
    }
    memset(s_rec, 0, sizeof(s_rec));
    s_nrec = 0;
    s_block = 0;
    s_active = true;
    save();
    begin_block();
    return true;
}

void raillab_stop(void)
{
    if (!s_active) {
        return;
    }
    restore_all();
    s_active = false;
    save();
    snprintf(s_status, sizeof(s_status), "Rail test: stopped (%d blocks)", s_nrec);
}

void raillab_screen_off(void)
{
    if (s_active) {
        apply_cut();
    }
}

void raillab_screen_on(void)
{
    if (s_active) {
        restore_all();
    }
}

void raillab_tick(void)
{
    if (!s_active || esp_timer_get_time() - s_t0 < BLOCK_US) {
        return;
    }
    restore_all();                                    /* measure and change with everything powered */
    end_block();
    s_block++;
    if (s_block >= NBLOCKS) {
        s_active = false;
        save();
        snprintf(s_status, sizeof(s_status), "Rail test: done (%d blocks)", s_nrec);
        evlog_add("rl_done", "", s_nrec, 0);
        return;
    }
    save();
    begin_block();
    apply_cut();                                      /* the screen is off: the new block starts now */
}

const char *raillab_status(void)
{
    return s_status;
}

void raillab_dump(void)
{
    if (!raillab_supported()) {
        return;
    }
    printf("RAILLAB,status,%s,boot_regs=%02X/%02X/%02X\n", s_status, s_orig[0], s_orig[1], s_orig[2]);
    printf("RAILLAB,block,output,minutes,mv0,mv1,mv_per_h,gauge0,gauge1,screen_on_s,asleep_pct,panel_ok\n");
    for (int i = 0; i < s_nrec; i++) {
        const rec_t *r = &s_rec[i];
        double per_h = r->minutes ? (r->mv0 - r->mv1) * 60.0 / r->minutes : 0;
        printf("RAILLAB,%u,%s,%u,%d,%d,%.1f,%d,%d,%u,%.1f,%u\n", r->block, block_rail(r->block)->name, r->minutes,
               r->mv0, r->mv1, per_h, r->g0, r->g1, r->screen_on_s, r->asleep_pm / 10.0, r->panel_ok);
    }
    printf("RAILLAB,end\n");
}
