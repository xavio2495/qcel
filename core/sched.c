#include "sched.h"
#include <stddef.h>

#define RTA_MAX_ITER 100000u

int qcel_blocking_term(uint64_t max_job_cycles, uint64_t ring_overhead_cycles,
                       uint32_t depth, uint64_t *b_out)
{
    if (!b_out || depth == 0) return QCEL_E_INVAL;
    if (depth == 1) {
        if (max_job_cycles > UINT64_MAX - ring_overhead_cycles) return QCEL_E_2BIG;
        *b_out = max_job_cycles + ring_overhead_cycles;
        return QCEL_OK;
    }
    if (max_job_cycles > UINT64_MAX / depth) return QCEL_E_2BIG;
    *b_out = max_job_cycles * depth;
    return QCEL_OK;
}

int qcel_response_time(const qcel_task *ts, unsigned n, unsigned i, uint64_t *r_out)
{
    uint64_t base, r, next;
    unsigned j, it;

    if (!ts || !r_out || n > QCEL_RTA_MAX_TASKS || i >= n) return QCEL_E_INVAL;
    for (j = 0; j < n; j++) {
        unsigned k;
        if (ts[j].cost == 0 || ts[j].period == 0) return QCEL_E_INVAL;
        for (k = j + 1; k < n; k++) if (ts[k].prio == ts[j].prio) return QCEL_E_INVAL;
    }
    base = 0; /* B_i */
    for (j = 0; j < n; j++) if (ts[j].prio < ts[i].prio && ts[j].cost > base) base = ts[j].cost;
    if (base > UINT64_MAX - ts[i].cost) return QCEL_E_UNSCHED;
    base += ts[i].cost;

    r = base;
    for (it = 0; it < RTA_MAX_ITER; it++) {
        next = base;
        for (j = 0; j < n; j++) {
            uint64_t q, term;
            if (ts[j].prio <= ts[i].prio) continue;
            q = r / ts[j].period + (r % ts[j].period != 0);
            if (q > UINT64_MAX / ts[j].cost) return QCEL_E_UNSCHED;
            term = q * ts[j].cost;
            if (term > UINT64_MAX - next) return QCEL_E_UNSCHED;
            next += term;
        }
        if (next > ts[i].deadline) return QCEL_E_UNSCHED;
        if (next == r) { *r_out = r; return QCEL_OK; }
        r = next;
    }
    return QCEL_E_UNSCHED;
}
