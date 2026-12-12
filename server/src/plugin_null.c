#include "plugin.h"
#include <stdlib.h>
#include <string.h>

/* A device that completes every job at once, for host tests. */
struct null_priv { struct qcel_cqe q[QCEL_MAX_INFLIGHT * 2]; unsigned head, tail, resets; };

static int n_probe(struct qcel_dev *d) { (void)d; return 0; }
static int n_init(struct qcel_dev *d) { (void)d; return 0; }

int qcel_null_push(struct qcel_dev *d, const struct qcel_cqe *c)
{
    struct null_priv *p = d->priv;
    if (p->tail - p->head >= sizeof p->q / sizeof p->q[0]) return -1;
    p->q[p->tail++ % (sizeof p->q / sizeof p->q[0])] = *c;
    return 0;
}

static int n_submit(struct qcel_dev *d, const struct qcel_desc *desc)
{
    struct qcel_cqe c;
    c.job_id = desc->job_id; c.status = QCEL_E_OK; c.reserved = 0; c.cycles = 1;
    return qcel_null_push(d, &c);
}

static int n_drain(struct qcel_dev *d, struct qcel_cqe *out, int max)
{
    struct null_priv *p = d->priv;
    int n = 0;
    while (n < max && p->head != p->tail) out[n++] = p->q[p->head++ % (sizeof p->q / sizeof p->q[0])];
    return n;
}

static int n_reset(struct qcel_dev *d)
{
    struct null_priv *p = d->priv;
    p->head = p->tail = 0; p->resets++;
    return 0;
}

static int n_knob(struct qcel_dev *d, enum qcel_knob k, uint32_t v) { (void)d; (void)k; (void)v; return -1; }
static uint64_t n_est(const struct qcel_dev *d, const qcel_job *j) { return qcel_estimate_cycles(&d->cost, j); }

static uint64_t n_cycles(struct qcel_dev *d) { struct null_priv *p = d->priv; return p->tail; }

const struct qcel_dev_ops qcel_null_ops = { n_probe, n_init, n_submit, n_drain, n_reset, n_knob, n_est, n_cycles, NULL, NULL, NULL, NULL };

int qcel_null_dev_init(struct qcel_dev *d, uint32_t ring_size)
{
    memset(d, 0, sizeof *d);
    d->priv = calloc(1, sizeof(struct null_priv));
    if (!d->priv) return -1;
    d->ops = &qcel_null_ops;
    d->ring_size = ring_size;
    qcel_jobtab_init(&d->jobs, ring_size > 1 ? ring_size - 1 : 0); /* outstanding stays below the ring size */
    return 0;
}

void qcel_null_dev_free(struct qcel_dev *d) { free(d->priv); d->priv = NULL; }
