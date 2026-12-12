#include "validator.h"
#include <stddef.h>

void qcel_bufs_init(qcel_bufs *t)
{
    unsigned i;
    if (!t) return;
    for (i = 0; i < QCEL_MAX_BUFS; i++) { t->bufs[i].used = 0; t->bufs[i].id = 0; t->bufs[i].ctx = 0; t->bufs[i].size = 0; }
}

static int find_idx(const qcel_bufs *t, uint32_t id)
{
    int i;
    for (i = 0; i < QCEL_MAX_BUFS; i++)
        if (t->bufs[i].used && t->bufs[i].id == id) return i;
    return -1;
}

int qcel_bufs_slot(const qcel_bufs *t, uint32_t id) { return t ? find_idx(t, id) : -1; }

static const qcel_buf *find(const qcel_bufs *t, uint32_t id)
{
    int i = find_idx(t, id);
    return i < 0 ? NULL : &t->bufs[i];
}

int qcel_bufs_add(qcel_bufs *t, uint32_t id, uint64_t ctx, uint64_t size)
{
    unsigned i;
    if (!t || size == 0 || ctx == 0) return QCEL_E_INVAL;
    if (find(t, id)) return QCEL_E_EXIST;
    for (i = 0; i < QCEL_MAX_BUFS; i++) {
        if (!t->bufs[i].used) {
            t->bufs[i].id = id; t->bufs[i].ctx = ctx; t->bufs[i].size = size; t->bufs[i].used = 1;
            return QCEL_OK;
        }
    }
    return QCEL_E_NOSPC;
}

int qcel_bufs_remove(qcel_bufs *t, uint32_t id, uint64_t ctx)
{
    int i;
    if (!t) return QCEL_E_INVAL;
    i = find_idx(t, id);
    if (i < 0 || t->bufs[i].ctx != ctx) return QCEL_E_PERM;
    t->bufs[i].used = 0;
    return QCEL_OK;
}

static int mul64(uint64_t a, uint64_t b, uint64_t *r)
{
    if (a && b > UINT64_MAX / a) return 1;
    *r = a * b;
    return 0;
}

/* Reference must name a buffer of ctx and fit it. */
static int check_ref(const qcel_bufs *t, uint64_t ctx, const qcel_ref *r)
{
    const qcel_buf *b = find(t, r->buf_id);
    if (!b || b->ctx != ctx) return QCEL_E_PERM;
    if (r->off > b->size || (uint64_t)r->len > b->size - r->off) return QCEL_E_RANGE;
    return QCEL_OK;
}

/* Expected int8 element counts for each operand; QCEL_E_DIMS if degenerate or overflowing. */
static int shape(const qcel_subreq *s, uint64_t *in, uint64_t *wt, uint64_t *out)
{
    const uint32_t *d = s->d;
    uint64_t a, ho, wo;
    unsigned i, n = s->op == QCEL_OP_GEMM ? 3 : s->op == QCEL_OP_CONV ? 6 : 0;

    for (i = 0; i < n; i++) if (d[i] == 0) return QCEL_E_DIMS;
    for (i = n; i < 6; i++) if (d[i] != 0) return QCEL_E_DIMS; /* unused dims are zero */
    if (s->op == QCEL_OP_CONV)
        for (i = 0; i < n; i++) if (d[i] > 0xffffu) return QCEL_E_DIMS; /* descriptor packs u16 */
    if (s->op == QCEL_OP_GEMM) {
        *in = (uint64_t)d[0] * d[2]; /* u32*u32 fits u64 */
        *wt = (uint64_t)d[2] * d[1];
        *out = (uint64_t)d[0] * d[1];
        return QCEL_OK;
    }
    if (s->op == QCEL_OP_CONV) {
        if (d[4] > d[0] || d[4] > d[1]) return QCEL_E_DIMS;
        ho = (d[0] - d[4]) / d[5] + 1;
        wo = (d[1] - d[4]) / d[5] + 1;
        if (mul64((uint64_t)d[0] * d[1], d[2], in)) return QCEL_E_DIMS;
        if (mul64((uint64_t)d[4] * d[4], d[2], &a) || mul64(a, d[3], wt)) return QCEL_E_DIMS;
        if (mul64(ho * wo, d[3], out)) return QCEL_E_DIMS;
        return QCEL_OK;
    }
    /* RELU: element count is the input length itself */
    *in = s->in.len; *wt = 0; *out = s->in.len;
    return QCEL_OK;
}

int qcel_validate_submit(const qcel_bufs *t, uint64_t ctx, const qcel_subreq *s,
                         const qcel_cost_params *p, uint64_t max_job_cycles,
                         uint64_t *est_out)
{
    qcel_job j;
    uint64_t in, wt, out, est;
    int rc;
    unsigned i;

    if (!t || !s || !p || !est_out || ctx == 0) return QCEL_E_INVAL;
    if (s->op != QCEL_OP_GEMM && s->op != QCEL_OP_CONV && s->op != QCEL_OP_RELU) return QCEL_E_INVAL;
    if (s->in.len == 0 || s->out.len == 0) return QCEL_E_INVAL;

    rc = check_ref(t, ctx, &s->in); if (rc) return rc;
    rc = check_ref(t, ctx, &s->out); if (rc) return rc;
    if (s->op == QCEL_OP_RELU) {
        if (s->wt.len != 0) return QCEL_E_DIMS;
    } else {
        if (s->wt.len == 0) return QCEL_E_INVAL;
        rc = check_ref(t, ctx, &s->wt); if (rc) return rc;
    }

    rc = shape(s, &in, &wt, &out); if (rc) return rc;
    if (in != s->in.len || wt != s->wt.len || out != s->out.len) return QCEL_E_DIMS;

    j.op = s->op; j.in_len = s->in.len; j.wt_len = s->wt.len; j.out_len = s->out.len;
    for (i = 0; i < 6; i++) j.d[i] = s->d[i];
    if (p->max_tensor_bytes && (j.in_len > p->max_tensor_bytes || j.wt_len > p->max_tensor_bytes ||
                                j.out_len > p->max_tensor_bytes)) return QCEL_E_2BIG;
    if (p->max_dim) for (i = 0; i < 6; i++) if (j.d[i] > p->max_dim) return QCEL_E_DIMS;
    if (p->max_macs) {
        uint64_t macs = qcel_job_macs(&j);
        if (macs == QCEL_CYCLES_INVALID || macs > p->max_macs) return QCEL_E_2BIG;
    }
    est = qcel_estimate_cycles(p, &j);
    if (est == QCEL_CYCLES_INVALID || est > max_job_cycles) return QCEL_E_2BIG;
    *est_out = est;
    return QCEL_OK;
}
