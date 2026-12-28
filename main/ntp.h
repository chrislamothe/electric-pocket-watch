#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Network time, measured. ESP-IDF's SNTP client takes the server's transmit time as "now" when the
 * reply arrives, so the clock was set late by the return trip: on Wi-Fi in power save, or on a weak
 * link, by up to 0.65 s (syncs seconds apart in the Dec 2026 logs disagreed by that much).
 *
 * Here four pool servers are asked, all four NTP timestamps are used (RFC 5905: half the measured
 * round trip is added to the server's time) and the exchange with the shortest round trip wins, if
 * another reply agrees with it. Its uncertainty comes from the measurement: half the round trip
 * plus what the server says about itself.
 */
typedef struct {
    int64_t utc_us;             /* UTC ... */
    int64_t mono_us;            /* ... at this esp_timer instant */
    int64_t unc_us;
    int64_t delay_us;           /* round trip of the exchange used */
    int replies, agree;         /* valid replies, and how many servers agree with the one used (its own included) */
} ntp_result_t;

/* Blocks for one round trip when all goes well (typically < 0.5 s with DNS), up to ~8 s otherwise.
 * stop (optional) is polled at least every 0.25 s; true gives up. Needs a network connection. */
bool ntp_measure(ntp_result_t *out, bool (*stop)(void));

/* Same, with the servers named (tests/host). At most NTP_SERVERS. */
#define NTP_SERVERS 4
bool ntp_measure_from(const char *const *hosts, int n, const char *port, ntp_result_t *out, bool (*stop)(void));
