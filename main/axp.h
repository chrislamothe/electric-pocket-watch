#pragma once

#include <stdbool.h>
#include "driver/i2c_master.h"
#include "battery_model.h"

/*
 * AXP2101 PMIC (I2C 0x34). Its IRQ line does not reach an ESP32 GPIO on any supported board, so it is polled.
 * Register map per XPowersLib (XPowersAXP2101.hpp):
 *   0x00 STATUS1: bit5 VBUS good, bit3 battery present
 *   0x01 STATUS2: bits[7:5] 0 standby, 1 charging, 2 discharging; bit3 held back by the input voltage;
 *        bits[2:0] phase of the charge (axp_phase_t)
 *   0x30 ADC channel enable: bit0 battery voltage
 *   0x34/0x35 battery voltage, 13 bits ((0x34 & 0x1F) << 8 | 0x35), mV
 *   0x64 charge target voltage: bits[2:0] 1=4.0 2=4.1 3=4.2 4=4.35 5=4.4 V
 *   0x24 bits[2:0] VOFF: power cut at 2600 + 100*n mV (set to 3.0 V at init to spare the cell)
 *   0x10 bit0 software power-off
 *   0x20 power-on source: bit0 PWR key, bit2 VBUS inserted, bit3 battery, bit4 battery inserted
 *   0x21 power-off source: bit1 software, bit2 PWR held, bit3 VSYS under-voltage (VOFF),
 *        bit4 VBUS over-voltage, bit5 DC-DC under-voltage, bit6 DC-DC over-voltage, bit7 over-temp
 *   0x68 bit0 battery detection enable
 *   0xA4 fuel-gauge percentage (depends on battery parameters loaded in the PMIC)
 */
typedef enum { AXP_CHG_STANDBY = 0, AXP_CHG_CHARGING = 1, AXP_CHG_DISCHARGING = 2, AXP_CHG_UNKNOWN = 3 } axp_charge_t;

bool axp_init(i2c_master_bus_handle_t bus);
bool axp_vbus_good(void);

/* PWR long press = PMIC power-off after 6 s (0x22 bit1 on, bit0 off; 0x27 bits[3:2]). */
void axp_configure_power_key(void);
void axp_configure_charger(void);            /* charge termination at 25 mA (see axp.c) */

int axp_battery_mv(void);            /* battery voltage in mV, -1 if no battery / read failed */
int axp_gauge_percent(void);         /* PMIC fuel-gauge %, -1 if unavailable */
axp_charge_t axp_charge_state(void);
int axp_charge_target_mv(void);      /* configured charge termination voltage, -1 if unknown */
int axp_shutdown_mv(void);           /* VOFF: system powers off below this (0x24 bits[2:0], 2600 + 100*n) */

/* Phase of the charge (0x01 bits[2:0], AXP2101 datasheet REG01H). */
typedef enum { AXP_PH_TRICKLE, AXP_PH_PRE, AXP_PH_CC, AXP_PH_CV, AXP_PH_DONE, AXP_PH_STOPPED } axp_phase_t;
typedef struct {
    bool battery;                    /* battery present */
    axp_phase_t phase;
    bool idle;                       /* no current into or out of the battery */
    bool held;                       /* less than the set current: input voltage or current limit, heat */
} axp_charger_t;
bool axp_charger(axp_charger_t *out);
int axp_charge_current_ma(void);     /* set charge current (0x62), -1 on error */
int axp_termination_ma(void);        /* current at which the charge ends (0x63), -1 on error */

/* Battery % used by the watch: from the measured voltage, on the curve of the attached battery
 * (battery.c; BOARD_BATTERY_CURVE until one is learned). The PMIC gauge is only reported alongside,
 * because its estimate depends on battery parameters that are not known to match this cell.
 * -1 when there is no battery. */
int axp_battery_percent(void);
void axp_set_curve(const bm_curve_t *c);

/* "At rest" reading: taken while the display is dark (on wake before the screen lights, and by the
 * battery log while asleep). The AMOLED's current makes the cell voltage dip by an amount that
 * depends on how bright the face is, so live readings differ between faces; the indicator uses
 * this instead. Falls back to a live reading until the first rest sample exists. */
#define AXP_SCREEN_SAG_MV 35         /* screen-on reading is this much below the screen-off one */
void axp_rest_update(void);
void axp_rest_set_loaded(int mv);    /* screen-on reading, corrected by AXP_SCREEN_SAG_MV */
int axp_rest_mv(void);
int axp_rest_percent(void);
/* Percentage to show. On battery: the light-load voltage on the curve. On USB the voltage reads high, so battery.c
 * says how far the charge has come (axp_set_charge_percent); the PMIC's own percentage only where that is not known
 * (started without a reading from before the cable). 100 once the charger is done. -1 without a battery.
 * *charging (optional): a charge is going on. */
int axp_display_percent(bool *charging);
void axp_set_charge_percent(int pct);        /* battery.c; -1 = not known */
void axp_set_rest_limit(int pct);            /* battery.c: just unplugged, the voltage still reads high; -1 = none */
int axp_mv_to_percent(int mv);

int axp_power_on_source(void);       /* raw 0x20, -1 on error */
int axp_power_off_source(void);      /* raw 0x21, -1 on error */
void axp_power_off(void);            /* PMIC turns every rail off; USB or the PWR key powers on again */

void axp_irq_quiet(void);                   /* disable every PMIC interrupt source, clear status */

/* PMIC die temperature in tenths of a degree C (coarse ambient proxy); INT16_MIN if unreadable. */
int16_t axp_die_temp_c10(void);
/* SYSTEM,axp line for the USB log: raw power-path and regulator registers. */
void axp_dump(void);
