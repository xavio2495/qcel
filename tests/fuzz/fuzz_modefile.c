#include "../../modes/modefile.h"
#include <stdlib.h>
#include <string.h>

/* First byte picks standalone parsing or merging over the built-in modes. Anything accepted must stay inside the
   declared limits, and rendering it then parsing the text must give the same values back. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static qcel_modefile a, b;
    static char text[QCEL_MD_MAX_FILE];
    unsigned line, i, k;
    int rc, n;

    if (size < 1) return 0;
    rc = data[0] & 1 ? qcel_modes_load((const char *)data + 1, size - 1, &a, &line)
                     : qcel_modes_parse((const char *)data + 1, size - 1, &a, &line);
    if (rc != QCEL_MD_OK) {
        if (a.n_modes || a.n_profiles) abort();
        return 0;
    }
    for (i = 0; i < a.n_modes; i++) {
        const qcel_mode *m = &a.mode[i];
        if (m->clk_div < 1 || m->clk_div > 8 || m->queue_depth < 1 || m->queue_depth > 64 ||
            m->max_job_cycles < 1 || m->max_job_cycles > QCEL_MD_JOB_CYCLES_MAX || m->batch_window > QCEL_MD_BATCH_MAX_NS ||
            m->n_sched > QCEL_MD_MAX_SCHED) abort();
        for (k = 0; k < m->n_sched; k++)
            if (m->sched[k].prio < 1 || m->sched[k].prio > 255 ||
                (m->sched[k].sporadic && (m->sched[k].low_prio >= m->sched[k].prio || m->sched[k].budget > m->sched[k].period))) abort();
    }
    for (i = 0; i < a.n_profiles; i++)
        if (!qcel_modes_find(&a, a.profile[i].mode)) abort();
    if (a.has_policy && a.policy.has_thermal && a.policy.thermal_exit >= a.policy.thermal_enter) abort();
    n = qcel_modes_render(&a, text, sizeof text);
    if (n < 0) return 0;     /* a file near the size limit can render larger than the limit; that is allowed */
    if (data[0] & 1) {
        if (qcel_modes_load(text, (size_t)n, &b, &line) != QCEL_MD_OK || memcmp(&a, &b, sizeof a) != 0) abort();
    } else if (qcel_modes_parse(text, (size_t)n, &b, &line) != QCEL_MD_OK || memcmp(&a, &b, sizeof a) != 0) {
        abort();
    }
    return 0;
}
