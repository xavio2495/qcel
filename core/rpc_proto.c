#include "rpc_proto.h"
#include <string.h>

static void p16(uint8_t *o, uint16_t v) { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *o, uint32_t v) { p16(o, (uint16_t)v); p16(o + 2, (uint16_t)(v >> 16)); }
static void p64(uint8_t *o, uint64_t v) { p32(o, (uint32_t)v); p32(o + 4, (uint32_t)(v >> 32)); }
static uint16_t g16(const uint8_t *i) { return (uint16_t)(i[0] | i[1] << 8); }
static uint32_t g32(const uint8_t *i) { return g16(i) | (uint32_t)g16(i + 2) << 16; }
static uint64_t g64(const uint8_t *i) { return g32(i) | (uint64_t)g32(i + 4) << 32; }

void qcel_rpc_hdr_pack(uint8_t out[QCEL_RPC_HDR], uint16_t type, uint32_t len, uint64_t seq)
{
    p32(out, QCEL_RPC_MAGIC); p16(out + 4, QCEL_RPC_VERSION); p16(out + 6, type); p32(out + 8, len); p64(out + 12, seq);
}

int qcel_rpc_hdr_parse(const uint8_t in[QCEL_RPC_HDR], uint16_t *type, uint32_t *len, uint64_t *seq)
{
    uint16_t t = g16(in + 6);
    if (g32(in) != QCEL_RPC_MAGIC || g16(in + 4) != QCEL_RPC_VERSION) return QCEL_RPC_E_FRAME;
    if (t != QCEL_RPC_HELLO && t != QCEL_RPC_AUTH && t != QCEL_RPC_READY && t != QCEL_RPC_JOB && t != QCEL_RPC_RESULT) return QCEL_RPC_E_FRAME;
    if (g32(in + 8) > QCEL_RPC_MAX_PAYLOAD) return QCEL_RPC_E_FRAME;
    *type = t; *len = g32(in + 8); *seq = g64(in + 12);
    return QCEL_RPC_OK;
}

size_t qcel_rpc_job_pack(const qcel_rpc_job *j, uint8_t *out, size_t cap)
{
    unsigned i;
    if (!j || !out || cap < QCEL_RPC_JOB_META || j->job_id == 0) return 0;
    p32(out, j->job_id); p16(out + 4, j->job.op); p16(out + 6, 0);
    for (i = 0; i < 6; i++) p32(out + 8 + 4 * i, j->job.d[i]);
    p32(out + 32, j->job.in_len); p32(out + 36, j->job.wt_len); p32(out + 40, j->job.out_len);
    return QCEL_RPC_JOB_META;
}

int qcel_rpc_job_parse(const uint8_t *p, size_t n, qcel_rpc_job *out, const uint8_t **in, const uint8_t **wt)
{
    unsigned i;
    uint64_t want;
    uint16_t op;
    if (!p || !out || !in || !wt || n < QCEL_RPC_JOB_META || n > QCEL_RPC_MAX_PAYLOAD) return QCEL_RPC_E_SHAPE;
    op = g16(p + 4);
    if (g32(p) == 0 || g16(p + 6) != 0 || (op != QCEL_OP_GEMM && op != QCEL_OP_CONV && op != QCEL_OP_RELU)) return QCEL_RPC_E_SHAPE;
    if (g32(p + 32) > QCEL_RPC_MAX_TENSOR || g32(p + 36) > QCEL_RPC_MAX_TENSOR || g32(p + 40) > QCEL_RPC_MAX_TENSOR) return QCEL_RPC_E_SHAPE;
    want = (uint64_t)QCEL_RPC_JOB_META + g32(p + 32) + g32(p + 36);
    if (want != n) return QCEL_RPC_E_SHAPE;
    memset(out, 0, sizeof *out);
    out->job_id = g32(p); out->job.op = op;
    for (i = 0; i < 6; i++) out->job.d[i] = g32(p + 8 + 4 * i);
    out->job.in_len = g32(p + 32); out->job.wt_len = g32(p + 36); out->job.out_len = g32(p + 40);
    *in = p + QCEL_RPC_JOB_META; *wt = p + QCEL_RPC_JOB_META + out->job.in_len;
    return QCEL_RPC_OK;
}

size_t qcel_rpc_result_pack(uint32_t job_id, uint16_t status, uint32_t out_len, uint8_t *out, size_t cap)
{
    if (!out || cap < QCEL_RPC_RES_META) return 0;
    p32(out, job_id); p16(out + 4, status); p16(out + 6, 0); p32(out + 8, out_len);
    return QCEL_RPC_RES_META;
}

int qcel_rpc_result_parse(const uint8_t *p, size_t n, uint32_t *job_id, uint16_t *status, uint32_t *out_len, const uint8_t **data)
{
    uint16_t st;
    uint32_t ol;
    if (!p || !job_id || !status || !out_len || !data || n < QCEL_RPC_RES_META || n > QCEL_RPC_MAX_PAYLOAD) return QCEL_RPC_E_SHAPE;
    st = g16(p + 4); ol = g32(p + 8);
    if (g16(p + 6) != 0 || (st != 0 && st != 1) || ol > QCEL_RPC_MAX_TENSOR) return QCEL_RPC_E_SHAPE;
    if (st != 0 && ol != 0) return QCEL_RPC_E_SHAPE;                       /* a failure carries no data */
    if ((uint64_t)QCEL_RPC_RES_META + ol != n) return QCEL_RPC_E_SHAPE;
    *job_id = g32(p); *status = st; *out_len = ol; *data = p + QCEL_RPC_RES_META;
    return QCEL_RPC_OK;
}
