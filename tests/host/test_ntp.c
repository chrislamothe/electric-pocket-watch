/* Host tests for main/ntp.c against four fake servers on 127.0.0.2-5. Build and run: make -C tests/host */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "ntp.h"

static int s_fail, s_run;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        s_run++;                                                                          \
        if (!(cond)) {                                                                    \
            s_fail++;                                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
        }                                                                                 \
    } while (0)

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

uint32_t esp_random(void) { return (uint32_t)rand() * 2654435761u ^ (uint32_t)rand(); }

/* ---------------------------------------------------------------- fake servers */
typedef struct {
    int up_ms, down_ms;         /* one-way delays */
    int64_t wrong_us;           /* its clock is off by this */
    int drop;                   /* requests ignored before the first answer; -1: never answers */
    bool forged;                /* does not return the request's timestamp */
    int stratum, leap, len;     /* 0: normal (2, 0, 48); stratum -1: "go away" */
} srv_t;

static srv_t s_srv[4];
static atomic_int s_seen[4];
static int s_fd[4];
static int64_t s_utc_base;      /* true UTC = s_utc_base + esp_timer */
static char s_port[8];

static int64_t utc_now(void) { return s_utc_base + esp_timer_get_time(); }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static void put_stamp(uint8_t *p, int64_t utc_us)
{
    put32(p, (uint32_t)(utc_us / 1000000 + 2208988800LL));      /* wraps in 2036, as on the wire */
    put32(p + 4, (uint32_t)(((uint64_t)(utc_us % 1000000) << 32) / 1000000));
}

static void *server(void *arg)
{
    int i = (int)(intptr_t)arg;
    for (;;) {
        uint8_t q[64], a[48] = {0};
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(s_fd[i], q, sizeof(q), 0, (struct sockaddr *)&from, &fl);
        srv_t c = s_srv[i];
        int k = atomic_fetch_add(&s_seen[i], 1);
        if (n < 48 || c.drop < 0 || k < c.drop) {
            continue;
        }
        usleep(c.up_ms * 1000);
        int64_t rx = utc_now() + c.wrong_us;
        a[0] = (uint8_t)(c.leap << 6 | 4 << 3 | 4);
        a[1] = c.stratum < 0 ? 0 : c.stratum ? c.stratum : 2;
        put32(a + 4, 655);                                       /* root delay 10 ms */
        put32(a + 8, 197);                                       /* root dispersion 3 ms */
        memcpy(a + 24, q + 40, 8);
        a[24] ^= c.forged;
        put_stamp(a + 32, rx);
        put_stamp(a + 40, utc_now() + c.wrong_us);
        usleep(c.down_ms * 1000);
        sendto(s_fd[i], a, c.len ? (size_t)c.len : sizeof(a), 0, (struct sockaddr *)&from, fl);
    }
    return NULL;
}

static void servers_start(void)
{
    uint16_t port = 0;
    for (int i = 0; i < 4; i++) {
        s_fd[i] = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = port};
        a.sin_addr.s_addr = htonl(0x7F000002u + (uint32_t)i);
        socklen_t al = sizeof(a);
        if (bind(s_fd[i], (struct sockaddr *)&a, sizeof(a)) || getsockname(s_fd[i], (struct sockaddr *)&a, &al)) {
            perror("bind");
            exit(1);
        }
        port = a.sin_port;
        pthread_t t;
        pthread_create(&t, NULL, server, (void *)(intptr_t)i);
        pthread_detach(t);
    }
    snprintf(s_port, sizeof(s_port), "%u", ntohs(port));
}

/* ---------------------------------------------------------------- cases */
static ntp_result_t s_r;
static int64_t s_err, s_took;

static bool measure(srv_t a, srv_t b, srv_t c, srv_t d, bool (*stop)(void))
{
    static const char *const H[4] = {"127.0.0.2", "127.0.0.3", "127.0.0.4", "127.0.0.5"};
    usleep(150000);                                             /* late answers of the last case are gone */
    srv_t s[4] = {a, b, c, d};
    memcpy(s_srv, s, sizeof(s));
    for (int i = 0; i < 4; i++) {
        atomic_store(&s_seen[i], 0);
    }
    memset(&s_r, 0, sizeof(s_r));
    int64_t t0 = esp_timer_get_time();
    bool ok = ntp_measure_from(H, 4, s_port, &s_r, stop);
    s_took = esp_timer_get_time() - t0;
    s_err = ok ? s_r.utc_us - (s_utc_base + s_r.mono_us) : 0;
    return ok;
}

#define NONE ((srv_t){.drop = -1})
#define NEAR_US 40000           /* true to ~1 ms; the rest is room for a busy test machine */
static bool stop_now(void) { return true; }

static void run_cases(void)
{
    /* All near: the first two that agree settle it in one round trip. */
    CHECK(measure((srv_t){.up_ms = 10, .down_ms = 10}, (srv_t){.up_ms = 20, .down_ms = 20}, (srv_t){.up_ms = 100, .down_ms = 100},
                  (srv_t){.up_ms = 60, .down_ms = 60}, NULL));
    CHECK(llabs(s_err) < NEAR_US && llabs(s_err) <= s_r.unc_us && s_r.agree >= 2 && s_took < 600000);

    /* The replies wait at the access point (the 0.65 s errors before 0.19): one that doesn't is enough to do
     * better, and the stated uncertainty covers the rest. */
    CHECK(measure((srv_t){.up_ms = 10, .down_ms = 600}, (srv_t){.up_ms = 10, .down_ms = 90}, (srv_t){.up_ms = 10, .down_ms = 500},
                  (srv_t){.up_ms = 10, .down_ms = 400}, NULL));
    CHECK(llabs(s_err) < 60000 && llabs(s_err) <= s_r.unc_us);
    CHECK(measure((srv_t){.up_ms = 5, .down_ms = 500}, (srv_t){.up_ms = 5, .down_ms = 550}, (srv_t){.up_ms = 5, .down_ms = 600},
                  (srv_t){.up_ms = 5, .down_ms = 650}, NULL));
    CHECK(llabs(s_err) <= s_r.unc_us && s_r.unc_us > 200000);

    /* A server with the wrong time answers first. */
    CHECK(measure((srv_t){.up_ms = 1, .down_ms = 1, .wrong_us = 10000000}, (srv_t){.up_ms = 40, .down_ms = 40},
                  (srv_t){.up_ms = 45, .down_ms = 45}, (srv_t){.up_ms = 50, .down_ms = 50}, NULL));
    CHECK(llabs(s_err) < NEAR_US && s_r.agree >= 2);

    /* Two servers that contradict each other: no answer rather than a coin toss. */
    CHECK(!measure((srv_t){.up_ms = 5, .down_ms = 5, .wrong_us = 3000000}, (srv_t){.up_ms = 5, .down_ms = 5}, NONE, NONE, NULL));

    /* Lost requests: the next round gets it. A lone server is used, with a wider bound. */
    CHECK(measure((srv_t){.up_ms = 5, .down_ms = 5, .drop = 1}, NONE, (srv_t){.up_ms = 8, .down_ms = 8, .drop = 1}, NONE, NULL));
    CHECK(llabs(s_err) < NEAR_US && s_took > 1900000 && s_took < 3500000);
    CHECK(measure(NONE, NONE, (srv_t){.up_ms = 5, .down_ms = 5}, NONE, NULL));
    CHECK(llabs(s_err) < NEAR_US && s_r.unc_us > 100000);

    /* Not answers: forged, unsynchronised, "go away", cut short. */
    CHECK(!measure((srv_t){.forged = true}, (srv_t){.leap = 3}, (srv_t){.stratum = -1}, (srv_t){.len = 40}, NULL));

    /* Nobody there; the radio is wanted for something else. */
    CHECK(!measure(NONE, NONE, NONE, NONE, NULL));
    CHECK(s_took < 8500000);
    CHECK(!measure(NONE, NONE, NONE, NONE, stop_now));
    CHECK(s_took < 400000);
}

int main(void)
{
    srand(1);
    servers_start();
    s_utc_base = 1798390000000000LL - esp_timer_get_time();     /* Dec 2026 */
    run_cases();

    s_utc_base = 2085978490000000LL - esp_timer_get_time();     /* 6 s before the 32-bit NTP seconds start over */
    srv_t near = {.up_ms = 5, .down_ms = 5};
    CHECK(measure(near, near, near, near, NULL));
    CHECK(llabs(s_err) < NEAR_US);
    s_utc_base = 2085978600000000LL - esp_timer_get_time();     /* and after */
    CHECK(measure(near, near, near, near, NULL));
    CHECK(llabs(s_err) < NEAR_US);

    printf("ntp: %d checks, %d failed\n", s_run, s_fail);
    return s_fail != 0;
}
