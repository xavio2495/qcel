#include "../../core/modes_core.h"
#include <string.h>

/* Input: env, two configs, then contracts. Whatever the bytes say, the check and the planner must answer. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_env e;
    qcel_cfg a, b, steps[QCEL_MAX_STEPS];
    qcel_contract c[QCEL_MAX_CONTRACTS];
    qcel_admit_why w;
    unsigned n, ns;
    size_t need = sizeof e + 2 * sizeof a;

    if (size < need) return 0;
    memcpy(&e, data, sizeof e); memcpy(&a, data + sizeof e, sizeof a); memcpy(&b, data + sizeof e + sizeof a, sizeof b);
    n = (unsigned)((size - need) / sizeof c[0]);
    if (n > 4) n = 4; /* the response-time search is quadratic in contracts times iterations: keep each run short */
    memcpy(c, data + need, n * sizeof c[0]);
    (void)qcel_admit_check(&e, c, n, &a, &w);
    (void)qcel_plan_transition(&e, c, n, &a, &b, steps, &ns, &w);
    return 0;
}
