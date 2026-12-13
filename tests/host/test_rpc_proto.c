#include "../../core/rpc_proto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static void header(void)
{
    uint8_t h[QCEL_RPC_HDR], g[QCEL_RPC_HDR];
    uint16_t t;
    uint32_t len;
    uint64_t seq;
    unsigned i, b;
    qcel_rpc_hdr_pack(h, QCEL_RPC_JOB, 1234, 0x1122334455667788ull);
    CHECK(qcel_rpc_hdr_parse(h, &t, &len, &seq) == 0 && t == QCEL_RPC_JOB && len == 1234 && seq == 0x1122334455667788ull);
    CHECK(h[0] == 'Q' && h[1] == 'R' && h[2] == 'P' && h[3] == 'C');                       /* the bytes on the wire */
    for (i = 0; i < QCEL_RPC_HDR; i++)                                                       /* every single-bit change of the fixed fields */
        for (b = 0; b < 8; b++) {
            int rc;
            memcpy(g, h, sizeof g); g[i] ^= (uint8_t)(1u << b);
            rc = qcel_rpc_hdr_parse(g, &t, &len, &seq);
            if (i < 6) CHECK(rc == QCEL_RPC_E_FRAME);                                        /* magic, version */
            if (i >= 8 && i < 12) { uint32_t fl = (uint32_t)g[8] | (uint32_t)g[9] << 8 | (uint32_t)g[10] << 16 | (uint32_t)g[11] << 24;
                                    CHECK(rc == (fl <= QCEL_RPC_MAX_PAYLOAD ? 0 : QCEL_RPC_E_FRAME)); }
        }
    qcel_rpc_hdr_pack(h, 0x99, 10, 0); CHECK(qcel_rpc_hdr_parse(h, &t, &len, &seq) == QCEL_RPC_E_FRAME);                    /* unknown type */
    qcel_rpc_hdr_pack(h, QCEL_RPC_JOB, QCEL_RPC_MAX_PAYLOAD, 0); CHECK(qcel_rpc_hdr_parse(h, &t, &len, &seq) == 0);
    qcel_rpc_hdr_pack(h, QCEL_RPC_JOB, QCEL_RPC_MAX_PAYLOAD + 1, 0); CHECK(qcel_rpc_hdr_parse(h, &t, &len, &seq) == QCEL_RPC_E_FRAME);   /* length cap */
    qcel_rpc_hdr_pack(h, QCEL_RPC_JOB, 0xffffffffu, 0); CHECK(qcel_rpc_hdr_parse(h, &t, &len, &seq) == QCEL_RPC_E_FRAME);
}

static void jobs(void)
{
    static uint8_t buf[QCEL_RPC_JOB_META + 100], bad[sizeof buf];
    qcel_rpc_job j, o;
    const uint8_t *in, *wt;
    unsigned i;
    memset(&j, 0, sizeof j);
    j.job_id = 77; j.job.op = QCEL_OP_GEMM; j.job.d[0] = 2; j.job.d[1] = 3; j.job.d[2] = 4; j.job.in_len = 8; j.job.wt_len = 12; j.job.out_len = 6;
    CHECK(qcel_rpc_job_pack(&j, buf, sizeof buf) == QCEL_RPC_JOB_META);
    for (i = 0; i < 20; i++) buf[QCEL_RPC_JOB_META + i] = (uint8_t)(0xA0 + i);
    CHECK(qcel_rpc_job_parse(buf, QCEL_RPC_JOB_META + 20, &o, &in, &wt) == 0);
    CHECK(o.job_id == 77 && o.job.op == QCEL_OP_GEMM && o.job.d[2] == 4 && o.job.in_len == 8 && o.job.wt_len == 12 && o.job.out_len == 6);
    CHECK(in == buf + QCEL_RPC_JOB_META && wt == in + 8 && in[0] == 0xA0 && wt[0] == 0xA8);
    CHECK(qcel_rpc_job_parse(buf, QCEL_RPC_JOB_META + 19, &o, &in, &wt) == QCEL_RPC_E_SHAPE);        /* data shorter or longer than declared */
    CHECK(qcel_rpc_job_parse(buf, QCEL_RPC_JOB_META + 21, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    CHECK(qcel_rpc_job_parse(buf, QCEL_RPC_JOB_META - 1, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    CHECK(qcel_rpc_job_parse(buf, 0, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    memcpy(bad, buf, sizeof bad); memset(bad, 0, 4);                                                   /* job id 0 */
    CHECK(qcel_rpc_job_parse(bad, QCEL_RPC_JOB_META + 20, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    memcpy(bad, buf, sizeof bad); bad[6] = 1;                                                          /* flags */
    CHECK(qcel_rpc_job_parse(bad, QCEL_RPC_JOB_META + 20, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    memcpy(bad, buf, sizeof bad); bad[4] = 9;                                                          /* op */
    CHECK(qcel_rpc_job_parse(bad, QCEL_RPC_JOB_META + 20, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    memcpy(bad, buf, sizeof bad); bad[35] = 0xff;                                                      /* in_len huge: no way to fit */
    CHECK(qcel_rpc_job_parse(bad, QCEL_RPC_JOB_META + 20, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    memcpy(bad, buf, sizeof bad); bad[32] = 0xff; bad[33] = 0xff; bad[34] = 0xff; bad[35] = 0xff;      /* in_len + wt_len wraps a 32-bit sum */
    bad[36] = 1; bad[37] = 0; bad[38] = 0; bad[39] = 0;
    CHECK(qcel_rpc_job_parse(bad, QCEL_RPC_JOB_META + 20, &o, &in, &wt) == QCEL_RPC_E_SHAPE);
    j.job_id = 0; CHECK(qcel_rpc_job_pack(&j, buf, sizeof buf) == 0);
    j.job_id = 1; CHECK(qcel_rpc_job_pack(&j, buf, QCEL_RPC_JOB_META - 1) == 0);
}

static void results(void)
{
    static uint8_t buf[QCEL_RPC_RES_META + 32];
    uint32_t id, ol;
    uint16_t st;
    const uint8_t *d;
    unsigned i;
    CHECK(qcel_rpc_result_pack(5, 0, 6, buf, sizeof buf) == QCEL_RPC_RES_META);
    for (i = 0; i < 6; i++) buf[QCEL_RPC_RES_META + i] = (uint8_t)i;
    CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META + 6, &id, &st, &ol, &d) == 0 && id == 5 && st == 0 && ol == 6 && d[5] == 5);
    CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META + 5, &id, &st, &ol, &d) == QCEL_RPC_E_SHAPE);
    CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META + 7, &id, &st, &ol, &d) == QCEL_RPC_E_SHAPE);
    CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META - 1, &id, &st, &ol, &d) == QCEL_RPC_E_SHAPE);
    buf[7] = 1; CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META + 6, &id, &st, &ol, &d) == QCEL_RPC_E_SHAPE); buf[7] = 0;       /* reserved */
    buf[4] = 2; CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META + 6, &id, &st, &ol, &d) == QCEL_RPC_E_SHAPE);                   /* the host cannot claim DMA errors, resets... */
    buf[4] = 6; CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META + 6, &id, &st, &ol, &d) == QCEL_RPC_E_SHAPE);
    buf[4] = 1; CHECK(qcel_rpc_result_parse(buf, QCEL_RPC_RES_META + 6, &id, &st, &ol, &d) == QCEL_RPC_E_SHAPE);                   /* a failure carries no data */
    CHECK(qcel_rpc_result_pack(5, 1, 0, buf, sizeof buf) == QCEL_RPC_RES_META && qcel_rpc_result_parse(buf, QCEL_RPC_RES_META, &id, &st, &ol, &d) == 0 && st == 1);
}

/* whatever random bytes do, an accepted payload satisfies its own invariants */
static void random_edits(void)
{
    static uint8_t buf[QCEL_RPC_JOB_META + 64];
    unsigned it, accepted = 0;
    qcel_rpc_job j;
    const uint8_t *in, *wt;
    for (it = 0; it < 200000; it++) {
        size_t n = QCEL_RPC_JOB_META + 64, k;
        for (k = 0; k < sizeof buf; k++) buf[k] = (uint8_t)rnd();
        if (rnd() % 2) { memset(buf, 0, 4); buf[0] = (uint8_t)(1 + rnd() % 200); buf[4] = (uint8_t)(1 + rnd() % 3); buf[5] = 0; buf[6] = buf[7] = 0;
                         memset(buf + 33, 0, 3); memset(buf + 37, 0, 3); memset(buf + 41, 0, 3); buf[32] = (uint8_t)(rnd() % 40); buf[36] = (uint8_t)(rnd() % 40); }
        if (rnd() % 3 == 0) n = rnd() % (sizeof buf + 1);
        if (qcel_rpc_job_parse(buf, n, &j, &in, &wt) == 0) {
            accepted++;
            CHECK(j.job_id != 0 && j.job.in_len <= QCEL_RPC_MAX_TENSOR && j.job.wt_len <= QCEL_RPC_MAX_TENSOR);
            CHECK(in + j.job.in_len == wt && wt + j.job.wt_len == buf + n);
        }
    }
    CHECK(accepted > 100);
}

int main(void)
{
    header();
    jobs();
    results();
    random_edits();
    printf("rpc_proto: ok (header bit flips and caps, job and result shapes, 200000 random payloads)\n");
    return 0;
}
