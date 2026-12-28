#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

/*
 * PCF85063 driver (I2C 0x51; 1.75 / 1.75-B / 2.06). Hardware access only: no policy, never touches
 * the system clock. Only main/clock.c calls it, under its hardware lock.
 *
 * Every calendar access is one burst of seconds..years (registers 04h..0Ah): the chip freezes its
 * counters for the duration of an access and keeps only one pending increment, so an access must
 * be one transaction and finish well within a second (NXP PCF85063A, "Setting and reading the time").
 * Kept in UTC, 24-hour mode.
 */
typedef enum {
    PCF_OK = 0,
    PCF_ABSENT,
    PCF_BUS,            /* I2C error / timeout */
    PCF_STOPPED,        /* STOP bit set (frozen) */
    PCF_OSC_LOST,       /* OS flag: oscillator stopped since the last write; time invalid */
    PCF_BAD_DATA,       /* not BCD, impossible date, or outside 2024..2099 */
    PCF_NO_TICK,        /* seconds did not advance within the deadline */
    PCF_VERIFY,         /* write not confirmed by read-back */
} pcf_status_t;

const char *pcf_status_text(pcf_status_t s);

/*
 * The registers at start-up. A chip whose supply comes back before it has fallen all the way (a battery change)
 * can come up with wrong registers and then needs a software reset (PCF85063A, "Software reset"). The one that
 * matters is CAP_SEL in Control_1: with a load of 12.5 pF instead of 7 the clock runs some 56 ppm, 5 s a day,
 * slower. A board can also have it from its factory firmware: Waveshare's driver (waveshare/pcf85063a) selects it,
 * with an offset of -13 steps, +56 ppm, to make up for it. So a chip that lost its time gets that reset, and one
 * that kept it gets its settings written again if they are not the ones this driver uses.
 */
#define PCF_REGS        18          /* 00h Control_1 .. 11h Timer_mode */

typedef struct {
    uint8_t found[PCF_REGS];        /* what the chip held when the watch started */
    bool reset;                     /* it had lost its time: software reset */
    bool fixed;                     /* it had kept its time, but had other settings: written again */
    bool rate;                      /* ... CAP_SEL among them: it ran at another rate until now */
} pcf_start_t;

bool pcf_init(i2c_master_bus_handle_t bus, pcf_start_t *start);
bool pcf_present(void);
bool pcf_regs(uint8_t r[PCF_REGS]);                 /* for the log */

/* One coherent calendar read: whole UTC second (sub-second phase unknown). */
pcf_status_t pcf_read(int64_t *utc_s);

/* Polls for the seconds rollover (deadline 1.3 s): returns the new second and the esp_timer time of
 * the rollover, bracketed by the two reads around it (*window_us = bracket width). */
pcf_status_t pcf_read_edge(int64_t *utc_s, int64_t *mono_us, int64_t *window_us);

/* Writes the time given by now_us() aligned to the second (STOP, load second S, release at
 * S + 0.492 s: first increment 0.5078 s after release, PCF85063A 8.2.1.4), restarts the clock on
 * every path, then verifies: running, OS clear, and reading S+1 after the next rollover. */
pcf_status_t pcf_write(int64_t (*now_us)(void));

/* Offset register (02h): trim code -64..+63, MODE 1 (one LSB 4.069 ppm, corrected every 4 minutes;
 * a positive code slows the clock). Reset to 0 when the chip loses power. */
bool pcf_offset_get(int *code, bool *mode1);
pcf_status_t pcf_offset_set(int code);              /* MODE 1; verified by read-back */
