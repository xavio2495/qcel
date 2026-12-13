#include "refops.h"
#include "../lib/include/qcel/qcel.h"

static int mul_ovf(uint64_t a, uint64_t b, uint64_t *o)
{
    if (a && b > UINT64_MAX / a) return 1;
    *o = a * b;
    return 0;
}

/* a*b*c = want, without overflow */
static int len3_is(uint64_t a, uint64_t b, uint64_t c, uint32_t want)
{
    uint64_t t;
    if (mul_ovf(a, b, &t) || mul_ovf(t, c, &t)) return 0;
    return t == want;
}

int qcel_ref_check(const qcel_job *j, const qcel_cost_params *lim)
{
    uint64_t macs;
    unsigned i;
    uint32_t maxd;

    if (!j) return QCEL_E_BADDESC;
    maxd = lim && lim->max_dim ? lim->max_dim : 0xffffffffu;
    switch (j->op) {
    case QCEL_OP_GEMM:
        for (i = 0; i < 3; i++) if (j->d[i] < 1 || j->d[i] > maxd) return QCEL_E_BADDESC;
        for (i = 3; i < 6; i++) if (j->d[i]) return QCEL_E_BADDESC;
        if (!len3_is(j->d[0], j->d[2], 1, j->in_len) || !len3_is(j->d[2], j->d[1], 1, j->wt_len) ||
            !len3_is(j->d[0], j->d[1], 1, j->out_len)) return QCEL_E_BADDESC;
        break;
    case QCEL_OP_CONV: {
        uint64_t ho, wo;
        for (i = 0; i < 6; i++) if (j->d[i] < 1 || j->d[i] > 65535u || j->d[i] > maxd) return QCEL_E_BADDESC;
        if (j->d[4] > j->d[0] || j->d[4] > j->d[1]) return QCEL_E_BADDESC;
        ho = (j->d[0] - j->d[4]) / j->d[5] + 1;
        wo = (j->d[1] - j->d[4]) / j->d[5] + 1;
        if (!len3_is(j->d[0], j->d[1], j->d[2], j->in_len)) return QCEL_E_BADDESC;
        if (!len3_is((uint64_t)j->d[4] * j->d[4], j->d[2], j->d[3], j->wt_len)) return QCEL_E_BADDESC;
        if (!len3_is(ho, wo, j->d[3], j->out_len)) return QCEL_E_BADDESC;
        break;
    }
    case QCEL_OP_RELU:
        for (i = 0; i < 6; i++) if (j->d[i]) return QCEL_E_BADDESC;
        if (j->in_len == 0 || j->wt_len != 0 || j->out_len != j->in_len) return QCEL_E_BADDESC;
        break;
    default:
        return QCEL_E_BADDESC;
    }
    if (lim && lim->max_tensor_bytes && (j->in_len > lim->max_tensor_bytes || j->wt_len > lim->max_tensor_bytes ||
                                         j->out_len > lim->max_tensor_bytes)) return QCEL_E_BADDESC;
    macs = qcel_job_macs(j);
    if (macs == QCEL_CYCLES_INVALID) return QCEL_E_BADDESC;
    if (lim && lim->max_macs && macs > lim->max_macs) return QCEL_E_BADDESC;
    return 0;
}

static int8_t sat(int64_t v) { return (int8_t)(v > 127 ? 127 : v < -128 ? -128 : v); }

int qcel_ref_run(const qcel_job *j, const int8_t *in, const int8_t *wt, int8_t *out)
{
    if (qcel_ref_check(j, NULL) || !in || !out || (j->wt_len && !wt)) return 1;
    if (j->op == QCEL_OP_GEMM) {
        uint32_t M = j->d[0], N = j->d[1], K = j->d[2], m, n, k;
        for (m = 0; m < M; m++)
            for (n = 0; n < N; n++) {
                int64_t acc = 0;   /* a CONV sum can pass 32 bits: 2^20 products of 2^14 */
                for (k = 0; k < K; k++) acc += (int64_t)in[(size_t)m * K + k] * wt[(size_t)k * N + n];
                out[(size_t)m * N + n] = sat(acc);
            }
    } else if (j->op == QCEL_OP_CONV) {
        uint32_t W = j->d[1], Ci = j->d[2], Co = j->d[3], k = j->d[4], s = j->d[5];
        uint32_t ho = (j->d[0] - k) / s + 1, wo = (W - k) / s + 1, oy, ox, co, ky, kx, ci;
        for (oy = 0; oy < ho; oy++)
            for (ox = 0; ox < wo; ox++)
                for (co = 0; co < Co; co++) {
                    int64_t acc = 0;   /* a CONV sum can pass 32 bits: 2^20 products of 2^14 */
                    for (ky = 0; ky < k; ky++)
                        for (kx = 0; kx < k; kx++) {
                            const int8_t *ip = in + ((size_t)(oy * s + ky) * W + (size_t)ox * s + kx) * Ci;
                            const int8_t *wp = wt + (((size_t)co * k + ky) * k + kx) * Ci;
                            for (ci = 0; ci < Ci; ci++) acc += (int64_t)ip[ci] * wp[ci];
                        }
                    out[((size_t)oy * wo + ox) * Co + co] = sat(acc);
                }
    } else {
        uint32_t i;
        for (i = 0; i < j->in_len; i++) out[i] = in[i] < 0 ? 0 : in[i];
    }
    return 0;
}
