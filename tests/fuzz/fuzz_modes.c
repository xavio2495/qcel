#include "../../core/modes_core.h"
#include "../../core/sched.h"
#include <string.h>

/* Input: env, two configs, then contracts. Whatever the bytes say, the check, the planner and the simulator
   must answer, within their work bounds (the fuzzer's -timeout turns a slow input into a failure). */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_env e;
    qcel_cfg a, b, steps[QCEL_MAX_STEPS];
    qcel_contract_def c[QCEL_MAX_CONTRACTS];
    qcel_admit_why w;
    uint64_t h;
    unsigned n, ns;
    size_t need = sizeof e + 2 * sizeof a;

    if (size < need) return 0;
    memcpy(&e, data, sizeof e); memcpy(&a, data + sizeof e, sizeof a); memcpy(&b, data + sizeof e + sizeof a, sizeof b);
    n = (unsigned)((size - need) / sizeof c[0]);
    if (n > QCEL_MAX_CONTRACTS) n = QCEL_MAX_CONTRACTS;
    memcpy(c, data + need, n * sizeof c[0]);
    (void)qcel_admit_check(&e, c, n, &a, &w);
    (void)qcel_plan_transition(&e, c, n, &a, &b, steps, &ns, &w);
    /* the simulator's own bounds refuse oversized runs; the fuzzer feeds it runs that are cheap to complete so it
       can reach the interesting paths, and the regress-slow seeds exercise the refusals */
    if (n && qcel_hyperperiod_ns(c, n, 100000000ull, &h) == 0) {
        uint64_t blk = qcel_cycles_to_ns(b.max_job_cycles, b.clk_div, e.f_hz);
        if (blk == UINT64_MAX || blk == 0 || 2 * h / blk < 3000) (void)qcel_refsim(&e, c, n, &b, NULL, 2 * h, NULL);
        else (void)qcel_refsim(&e, c, n, &b, NULL, 1000, NULL);
    }
    return 0;
}
