#include "jobtab.h"
#include <stddef.h>

void qcel_jobtab_init(qcel_jobtab *t, unsigned limit)
{
    unsigned i;
    if (!t) return;
    for (i = 0; i < QCEL_MAX_INFLIGHT; i++) { t->s[i].used = 0; t->s[i].job_id = 0; t->s[i].ctx = 0; }
    t->n = 0;
    t->limit = limit > QCEL_MAX_INFLIGHT ? QCEL_MAX_INFLIGHT : limit;
    t->next_id = 1;
}

static int live(const qcel_jobtab *t, uint32_t id)
{
    unsigned i;
    for (i = 0; i < QCEL_MAX_INFLIGHT; i++) if (t->s[i].used && t->s[i].job_id == id) return (int)i;
    return -1;
}

int qcel_jobtab_add(qcel_jobtab *t, uint32_t ctx, uint32_t *job_id)
{
    unsigned i;
    if (!t || !job_id || ctx == 0) return QCEL_E_INVAL;
    if (t->n >= t->limit) return QCEL_E_NOSPC;
    while (t->next_id == 0 || live(t, t->next_id) >= 0) t->next_id++; /* at most 64 live, so this ends */
    for (i = 0; i < QCEL_MAX_INFLIGHT; i++) {
        if (!t->s[i].used) {
            t->s[i].used = 1; t->s[i].job_id = t->next_id; t->s[i].ctx = ctx;
            *job_id = t->next_id++;
            t->n++;
            return QCEL_OK;
        }
    }
    return QCEL_E_NOSPC;
}

int qcel_jobtab_complete(qcel_jobtab *t, uint32_t job_id, uint32_t *ctx)
{
    int i;
    if (!t || !ctx) return QCEL_E_INVAL;
    i = job_id ? live(t, job_id) : -1;
    if (i < 0) return QCEL_E_PERM;
    *ctx = t->s[i].ctx;
    t->s[i].used = 0;
    t->n--;
    return QCEL_OK;
}

int qcel_jobtab_pop_any(qcel_jobtab *t, uint32_t *job_id, uint32_t *ctx)
{
    unsigned i;
    if (!t || !job_id || !ctx) return QCEL_E_INVAL;
    for (i = 0; i < QCEL_MAX_INFLIGHT; i++) {
        if (t->s[i].used) {
            *job_id = t->s[i].job_id; *ctx = t->s[i].ctx;
            t->s[i].used = 0; t->n--;
            return QCEL_OK;
        }
    }
    return QCEL_E_PERM;
}
