#include "cost.h"

static uint64_t cdiv(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }

/* a*b, or INVALID on overflow */
static uint64_t mul(uint64_t a, uint64_t b)
{
    if (a && b > UINT64_MAX / a) return QCEL_CYCLES_INVALID;
    return a * b;
}

uint64_t qcel_job_macs(const qcel_job *j)
{
    if (!j) return QCEL_CYCLES_INVALID;
    if (j->op == QCEL_OP_GEMM) return mul(mul(j->d[0], j->d[1]), j->d[2]);
    if (j->op == QCEL_OP_CONV) {
        uint64_t h = j->d[0], w = j->d[1], k = j->d[4], s = j->d[5];
        if (!s || k > h || k > w) return QCEL_CYCLES_INVALID;
        return mul(mul((h - k) / s + 1, (w - k) / s + 1), mul(mul(j->d[3], j->d[2]), k * k));
    }
    if (j->op == QCEL_OP_RELU) return 0;
    return QCEL_CYCLES_INVALID;
}

uint64_t qcel_estimate_cycles(const qcel_cost_params *p, const qcel_job *j)
{
    uint64_t macs, bytes, ws, spill, dma, c, m, t;

    if (!p || !j || !p->macs_per_cycle || !p->dma_bytes_per_cycle) return QCEL_CYCLES_INVALID;
    macs = qcel_job_macs(j);
    if (macs == QCEL_CYCLES_INVALID) return macs;

    bytes = (uint64_t)j->in_len + j->wt_len + j->out_len;
    ws = bytes; /* working set: all three buffers resident */
    spill = ws > p->sram_bytes ? mul(ws - p->sram_bytes, p->refetch_factor) : 0;
    if (spill == QCEL_CYCLES_INVALID) return spill;
    dma = bytes + spill;
    if (dma < bytes) return QCEL_CYCLES_INVALID;

    m = cdiv(macs, p->macs_per_cycle);
    t = cdiv(dma, p->dma_bytes_per_cycle);
    c = m > t ? m : t;
    if (c > UINT64_MAX - 1 - p->job_overhead) return QCEL_CYCLES_INVALID;
    return c + p->job_overhead;
}
