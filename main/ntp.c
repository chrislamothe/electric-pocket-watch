#include "ntp.h"

#include <string.h>
#include <sys/time.h>
#ifdef ESP_PLATFORM
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#else                                       /* tests/host */
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

static const char *TAG = "ntp";

#define ROUNDS          3
#define ROUND_US        2000000LL           /* servers may drop a second request that comes sooner */
#define POLL_US         250000LL            /* how often stop is looked at */
#define GOOD_DELAY_US   100000LL            /* good enough: no further round */
#define FAST_DELAY_US   60000LL             /* good enough: don't wait for the other replies */
#define MAX_DELAY_US    1500000LL
#define AGREE_US        20000LL             /* beyond the two half round trips */
#define PKT_LEN         48
#define UNIX_TO_NTP     2208988800LL        /* 1900 -> 1970, s */
#define NTP_ERA         4294967296LL
#define MIN_UTC_S       1704067200LL        /* 2024-01-01: earlier means the next NTP era (2036) */
#define MAX_SAMPLES     (NTP_SERVERS * ROUNDS)

typedef struct {
    int64_t off_us;             /* UTC - esp_timer */
    int64_t delay_us, unc_us;
    int server;
} sample_t;

typedef struct {
    struct sockaddr_in addr;
    bool resolved, waiting;
    uint32_t cookie[2];
    int64_t sent_us;
} server_t;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* 64-bit NTP timestamp to UTC microseconds. */
static int64_t stamp_us(const uint8_t *p)
{
    int64_t s = (int64_t)be32(p) - UNIX_TO_NTP;
    if (s < MIN_UTC_S) {
        s += NTP_ERA;
    }
    return s * 1000000 + (int64_t)(((uint64_t)be32(p + 4) * 1000000) >> 32);
}

/* 16.16 seconds to microseconds. */
static int64_t short_us(const uint8_t *p) { return (int64_t)(((uint64_t)be32(p) * 1000000) >> 16); }

/* A reply to this request? Fills *s. */
static bool parse(const uint8_t *b, int len, const server_t *srv, int64_t now_us, sample_t *s)
{
    if (len < PKT_LEN || (b[0] & 7) != 4 || (b[0] >> 6) == 3 || b[1] == 0 || b[1] > 15) {
        return false;                       /* not a server reply, unsynchronised, or "go away" (stratum 0) */
    }
    if (memcmp(b + 24, srv->cookie, 8) != 0) {
        return false;                       /* not an answer to what was sent: stale or forged */
    }
    if (be32(b + 32) == 0 || be32(b + 40) == 0) {
        return false;
    }
    int64_t t2 = stamp_us(b + 32), t3 = stamp_us(b + 40);
    int64_t delay = (now_us - srv->sent_us) - (t3 - t2);
    if (t3 < t2 || delay < -2000 || delay > MAX_DELAY_US) {
        return false;
    }
    delay = delay < 0 ? 0 : delay;
    int64_t server = short_us(b + 4) / 2 + short_us(b + 8);     /* its own distance to true time */
    if (server > 1000000) {
        return false;
    }
    s->off_us = t3 + delay / 2 - now_us;
    s->delay_us = delay;
    s->unc_us = delay / 2 + server + 1000;
    return true;
}

/* The shortest round trip among the replies that the most servers agree with. Returns its index, -1 if
 * two or more servers answered and all contradict each other. *agree: servers, not replies: one that
 * answers twice does not confirm itself. */
static int choose(const sample_t *s, int n, int *agree)
{
    int best = -1, best_votes = 0;
    unsigned answered = 0;
    for (int i = 0; i < n; i++) {
        unsigned with = 0;
        for (int j = 0; j < n; j++) {
            int64_t d = s[i].off_us - s[j].off_us;
            if ((d < 0 ? -d : d) <= (s[i].delay_us + s[j].delay_us) / 2 + AGREE_US) {
                with |= 1u << s[j].server;
            }
        }
        int votes = __builtin_popcount(with);
        if (votes > best_votes || (votes == best_votes && s[i].delay_us < s[best].delay_us)) {
            best = i;
            best_votes = votes;
        }
        answered |= 1u << s[i].server;
    }
    *agree = best_votes;
    return best_votes < 2 && __builtin_popcount(answered) > 1 ? -1 : best;
}

static void resolve(const char *host, const char *port, server_t *srv)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *res = NULL;
    if (getaddrinfo(host, port, &hints, &res) == 0 && res) {
        memcpy(&srv->addr, res->ai_addr, sizeof(srv->addr));
        srv->resolved = true;
    }
    if (res) {
        freeaddrinfo(res);
    }
}

static void ask(int fd, server_t *srv)
{
    uint8_t b[PKT_LEN] = {0x23};            /* version 4, client */
    srv->cookie[0] = esp_random();          /* the server returns the transmit field untouched */
    srv->cookie[1] = esp_random();
    memcpy(b + 40, srv->cookie, 8);
    srv->sent_us = esp_timer_get_time();
    srv->waiting = sendto(fd, b, sizeof(b), 0, (struct sockaddr *)&srv->addr, sizeof(srv->addr)) == (int)sizeof(b);
}

bool ntp_measure_from(const char *const *hosts, int n, const char *port, ntp_result_t *out, bool (*stop)(void))
{
    server_t srv[NTP_SERVERS];
    sample_t s[MAX_SAMPLES];
    int count = 0, agree = 0, best = -1;
    bool stopped = false;
    memset(srv, 0, sizeof(srv));
    n = n > NTP_SERVERS ? NTP_SERVERS : n;

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        ESP_LOGW(TAG, "no socket");
        return false;
    }
    for (int round = 0; round < ROUNDS && !stopped; round++) {
        int64_t start = esp_timer_get_time();
        int waiting = 0;
        for (int i = 0; i < n; i++) {
            if (!srv[i].resolved && esp_timer_get_time() - start < ROUND_US) {      /* a dead DNS server costs seconds */
                resolve(hosts[i], port, &srv[i]);
            }
        }
        for (int i = 0; i < n; i++) {
            if (srv[i].resolved) {
                ask(fd, &srv[i]);
                waiting += srv[i].waiting;
            }
        }
        if (!waiting && !count) {
            continue;                       /* no server address yet: nothing to wait for */
        }
        int64_t end = esp_timer_get_time() + ROUND_US;
        for (;;) {
            if ((stopped = stop && stop())) {
                break;
            }
            best = choose(s, count, &agree);
            if (best >= 0 && agree >= 2 && s[best].delay_us <= (waiting ? FAST_DELAY_US : GOOD_DELAY_US)) {
                goto done;
            }
            int64_t left = end - esp_timer_get_time();
            if (left <= 0) {
                break;
            }
            left = left > POLL_US ? POLL_US : left < 1000 ? 1000 : left;
            struct timeval tv = {.tv_sec = 0, .tv_usec = (int)left};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            uint8_t b[PKT_LEN + 20];
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            int len = recvfrom(fd, b, sizeof(b), 0, (struct sockaddr *)&from, &fl);
            int64_t now = esp_timer_get_time();
            for (int i = 0; len > 0 && i < n; i++) {
                if (srv[i].waiting && from.sin_addr.s_addr == srv[i].addr.sin_addr.s_addr &&
                    from.sin_port == srv[i].addr.sin_port && count < MAX_SAMPLES && parse(b, len, &srv[i], now, &s[count])) {
                    ESP_LOGI(TAG, "%s: round trip %d ms, server +-%d ms", hosts[i], (int)(s[count].delay_us / 1000),
                             (int)((s[count].unc_us - s[count].delay_us / 2) / 1000));
                    s[count++].server = i;
                    srv[i].waiting = false;
                    waiting--;
                    break;
                }
            }
        }
    }
done:
    close(fd);
    if (stopped || best < 0) {
        ESP_LOGW(TAG, "%s (%d replies)", stopped ? "stopped" : count ? "the servers disagree" : "no reply", count);
        return false;
    }
    int64_t now = esp_timer_get_time();
    out->mono_us = now;
    out->utc_us = now + s[best].off_us;
    out->delay_us = s[best].delay_us;
    out->unc_us = s[best].unc_us + (agree < 2 ? 100000 : 0);        /* a single server, unconfirmed */
    out->replies = count;
    out->agree = agree;
    ESP_LOGI(TAG, "using round trip %d ms: +-%d ms (%d servers agree, %d replies)", (int)(out->delay_us / 1000),
             (int)(out->unc_us / 1000), agree, count);
    return true;
}

bool ntp_measure(ntp_result_t *out, bool (*stop)(void))
{
    static const char *const HOSTS[NTP_SERVERS] = {"0.pool.ntp.org", "1.pool.ntp.org", "2.pool.ntp.org", "3.pool.ntp.org"};
    return ntp_measure_from(HOSTS, NTP_SERVERS, "123", out, stop);
}
