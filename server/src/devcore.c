#include "plugin.h"
#include <stddef.h>

static int qcel_dev_reset_fail_from(struct qcel_dev *d, struct qcel_cqe *out, uint32_t *ctxs, int k);

int qcel_dev_submit(struct qcel_dev *d, uint32_t ctx, struct qcel_desc *desc, uint32_t *job_id)
{
    uint32_t id, c;
    int rc;
    if (!d || !d->ops || !desc || !job_id) return QCEL_E_INVAL;
    rc = qcel_jobtab_add(&d->jobs, ctx, &id);
    if (rc) return rc;
    desc->job_id = id;
    rc = d->ops->submit(d, desc);
    if (rc) { (void)qcel_jobtab_complete(&d->jobs, id, &c); return QCEL_E_INVAL; }
    *job_id = id;
    return QCEL_OK;
}

int qcel_dev_drain(struct qcel_dev *d, struct qcel_cqe *out, uint32_t *ctxs)
{
    struct qcel_cqe raw[QCEL_MAX_INFLIGHT];
    int n, i, k = 0;
    uint32_t ctx;

    if (!d || !d->ops || !out || !ctxs) return QCEL_E_INVAL;
    n = d->ops->drain(d, raw, QCEL_MAX_INFLIGHT);
    if (n < 0 || n > QCEL_MAX_INFLIGHT) goto bad;
    for (i = 0; i < n; i++) {
        if (raw[i].status > QCEL_E_CTX_KILLED || raw[i].reserved != 0) goto bad;
        if (qcel_jobtab_complete(&d->jobs, raw[i].job_id, &ctx)) goto bad;
        out[k] = raw[i]; ctxs[k] = ctx; k++;
    }
    return k;
bad:
    d->faults++;
    return qcel_dev_reset_fail_from(d, out, ctxs, k);
}

static int qcel_dev_reset_fail_from(struct qcel_dev *d, struct qcel_cqe *out, uint32_t *ctxs, int k)
{
    uint32_t id, ctx;
    d->resets++;
    (void)d->ops->reset(d);
    while (k < QCEL_MAX_INFLIGHT && qcel_jobtab_pop_any(&d->jobs, &id, &ctx) == QCEL_OK) {
        out[k].job_id = id; out[k].status = QCEL_E_RESET; out[k].reserved = 0; out[k].cycles = 0;
        ctxs[k] = ctx; k++;
    }
    return k;
}

int qcel_dev_reset_fail(struct qcel_dev *d, struct qcel_cqe *out, uint32_t *ctxs)
{
    if (!d || !d->ops || !out || !ctxs) return QCEL_E_INVAL;
    d->faults++;
    return qcel_dev_reset_fail_from(d, out, ctxs, 0);
}
