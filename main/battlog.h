#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "battery_model.h"
#include "battlog_run.h"

/*
 * Battery log in its own flash partition ("battlog", 64 KB = 2048 records of 32 bytes, about
 * 21 days at one record per 15 min), so it survives the battery running flat. Each record: wall
 * clock (if synced), uptime, boot number, battery mV, PMIC gauge %, USB/charge state, and wake
 * counts since boot. The controller adds a timer wake to light sleep so samples continue while
 * the screen is off.
 *
 * Export: Settings > System > "Send log over USB" prints every record as CSV lines starting
 * with "BATTLOG," on the USB serial console. Boot records also carry the ESP32 reset reason and
 * the PMIC's power-on / power-off source registers, so the log says how the last run ended.
 */
#define BATTLOG_PERIOD_MIN     15
#define BATTLOG_LOW_PERIOD_MIN 2      /* on battery below BATTLOG_LOW_MV */
#define BATTLOG_LOW_MV         3500
#define BATTLOG_EMPTY_MV       3350   /* screen-off reading at which the watch powers itself off */
#define BATTLOG_RESTART_MV     3450   /* after an empty shutdown, minimum to start again on battery */

/* What turned the screen on. Stored in the three wake columns of the log (named button/tap/motion
 * before v0.11.2, when the watch still had tap wake). */
typedef enum { BATTLOG_WAKE_BOOT, BATTLOG_WAKE_PWR, BATTLOG_WAKE_USB } battlog_wake_t;

void battlog_init(void);                          /* find the partition and the write position */
bool battlog_last_run_ended_empty(void);          /* last record before this boot was "empty" */
void battlog_sample(const char *why);
bool battlog_due(void);
uint64_t battlog_us_until_due(void);
void battlog_note_wake(battlog_wake_t w);
void battlog_summary(char *buf, size_t len);      /* text for Settings > System */
void battlog_dump(void);                          /* CSV over the serial console */
int battlog_recent_mv(int32_t *out, int max);     /* most recent samples' mV, oldest first */
bool battlog_before_boot(rec_t *out);             /* the last record of the previous boot; false if none */
uint32_t battlog_seq(void);                       /* number the next record will have */
/* The last run from full to empty on the attached battery, looking at records from out->from on. */
void battlog_full_run(full_run_t *out);
/* That run as points for bm_curve_from_run(); returns how many. */
int battlog_run_points(uint32_t first, uint32_t last, bm_point_t *p, int max);
