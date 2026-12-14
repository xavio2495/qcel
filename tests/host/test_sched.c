#include "../../core/sched.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 12345;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

/* B is the longest lower-priority job. */
static int response_time(const qcel_task *ts, unsigned n, unsigned i, uint64_t *r_out)
{
    uint64_t b = 0;
    unsigned j;
    if (!ts || !r_out || n > QCEL_RTA_MAX_TASKS || i >= n) return QCEL_E_INVAL;
    for (j = 0; j < n; j++) if (ts[j].prio < ts[i].prio && ts[j].cost > b) b = ts[j].cost;
    return qcel_response_time_b(ts, n, i, b, r_out);
}

/* Reference: smallest R in [base, deadline] with f(R) <= R, by linear scan. */
static int brute(const qcel_task *ts, unsigned n, unsigned i, uint64_t *out)
{
    uint64_t b = 0, base, r;
    unsigned j;
    for (j = 0; j < n; j++) if (ts[j].prio < ts[i].prio && ts[j].cost > b) b = ts[j].cost;
    base = b + ts[i].cost;
    for (r = base; r <= ts[i].deadline; r++) {
        uint64_t f = base;
        for (j = 0; j < n; j++)
            if (j != i && ts[j].prio >= ts[i].prio) f += (r + ts[j].period - 1) / ts[j].period * ts[j].cost;
        if (f <= r) { *out = r; return 1; }
    }
    return 0;
}

int main(void)
{
    uint64_t b, r, ref;
    qcel_task ts[6];
    unsigned round, sched = 0, unsched = 0;

    CHECK(qcel_blocking_term(1000, 50, 1, &b) == 0 && b == 1050);
    CHECK(qcel_blocking_term(1000, 50, 4, &b) == 0 && b == 4000);
    CHECK(qcel_blocking_term(1000, 50, 0, &b) == QCEL_E_INVAL);
    CHECK(qcel_blocking_term(1000, 50, 1, NULL) == QCEL_E_INVAL);
    CHECK(qcel_blocking_term(UINT64_MAX, 1, 1, &b) == QCEL_E_2BIG);
    CHECK(qcel_blocking_term(UINT64_MAX / 2 + 1, 0, 2, &b) == QCEL_E_2BIG);

    for (round = 0; round < 100000; round++) {
        unsigned n = 1 + (unsigned)(rnd() % 6), i, j;
        for (j = 0; j < n; j++) {
            ts[j].cost = 1 + rnd() % 10;
            ts[j].period = 5 + rnd() % 60;
            ts[j].deadline = 5 + rnd() % 80;
            ts[j].prio = (uint32_t)(rnd() % 4); /* ties are common */
        }
        i = (unsigned)(rnd() % n);
        {
            int rc = response_time(ts, n, i, &r), ok = brute(ts, n, i, &ref);
            CHECK(rc == (ok ? QCEL_OK : QCEL_E_UNSCHED));
            if (ok) { CHECK(r == ref); sched++; } else unsched++;
        }
    }
    CHECK(sched > 1000 && unsched > 1000);

    /* hostile inputs */
    ts[0].cost = 0; ts[0].period = 1; ts[0].deadline = 1; ts[0].prio = 0;
    CHECK(response_time(ts, 1, 0, &r) == QCEL_E_INVAL);
    ts[0].cost = 1; ts[1] = ts[0];
    CHECK(response_time(ts, 2, 0, &r) == QCEL_E_UNSCHED); /* equal priority interferes */
    CHECK(response_time(ts, 1, 1, &r) == QCEL_E_INVAL);
    CHECK(response_time(NULL, 1, 0, &r) == QCEL_E_INVAL);
    CHECK(response_time(ts, 1, 0, NULL) == QCEL_E_INVAL);
    CHECK(response_time(ts, 1000, 0, &r) == QCEL_E_INVAL);
    ts[0].cost = UINT64_MAX; ts[0].deadline = UINT64_MAX; ts[0].prio = 5;
    ts[1].cost = UINT64_MAX; ts[1].prio = 1; ts[1].period = 1; ts[1].deadline = UINT64_MAX;
    CHECK(response_time(ts, 2, 0, &r) == QCEL_E_UNSCHED); /* overflow */
    printf("sched: ok (%u schedulable, %u not, all matched brute force)\n", sched, unsched);
    return 0;
}
