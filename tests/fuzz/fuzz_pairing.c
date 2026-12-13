#include "../../core/pairing.h"
#include <stdlib.h>
#include <string.h>

/* Any sequence of completions, faults and expiries: no evidence or fault is ever used twice, and a kill always names a context
   that really had evidence. Two bytes per event. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_pairing p;
    qcel_pair_verdict v[8];
    uint64_t seen_job[4096] = { 0 }, now = 1, ev_ctx[4096] = { 0 };
    unsigned n_seen = 0, i, k, n;
    size_t pos;

    qcel_pair_init(&p);
    for (pos = 0; pos + 1 < size; pos += 2) {
        uint8_t kind = data[pos] % 4, val = data[pos + 1];
        now += val;
        if (kind == 0) { uint64_t job = (uint64_t)pos + 1; n = qcel_pair_completion(&p, 1 + val % 5, job, val & 1, now, v, 8); if ((val & 1) && pos / 2 < 4096) ev_ctx[pos / 2] = 1 + val % 5; (void)job; }
        else if (kind == 1) n = qcel_pair_fault(&p, val, 0, now, v, 8);
        else if (kind == 2) n = qcel_pair_expire(&p, now, val, v, 8);
        else n = qcel_pair_completion(&p, 1 + val % 5, (uint64_t)pos + 1, 0, now, v, 8);
        for (k = 0; k < n; k++) {
            if (v[k].kind == QCEL_PAIR_KILL) {
                for (i = 0; i < n_seen; i++) if (seen_job[i] == v[k].job_id) abort();   /* used twice */
                if (n_seen < 4096) seen_job[n_seen++] = v[k].job_id;
                if (v[k].ctx_id < 1 || v[k].ctx_id > 5) abort();
                /* the job named is a completion that carried evidence, from exactly that context */
                if (v[k].job_id < 1 || (v[k].job_id - 1) / 2 >= 4096 || ev_ctx[(v[k].job_id - 1) / 2] != v[k].ctx_id) abort();
            }
        }
        if (qcel_pair_pending(&p) > QCEL_PAIR_FLT) abort();
    }
    return 0;
}
