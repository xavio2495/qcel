#include "../../core/refops.h"
#include "../../lib/include/qcel/qcel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static qcel_job job(uint16_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t il, uint32_t wl, uint32_t ol)
{
    qcel_job j;
    memset(&j, 0, sizeof j);
    j.op = op; j.d[0] = a; j.d[1] = b; j.d[2] = c; j.d[3] = d; j.d[4] = e; j.d[5] = f; j.in_len = il; j.wt_len = wl; j.out_len = ol;
    return j;
}

/* 2^20 products of (-128)*(-128) in one sum is 2^34: it must saturate to 127, not wrap a 32-bit accumulator (undefined behaviour). */
static void wide_sum(void)
{
    qcel_job c = job(QCEL_OP_CONV, 64, 64, 256, 1, 64, 1, 64 * 64 * 256, 64 * 64 * 256, 1);
    int8_t *a = malloc(64 * 64 * 256), *w = malloc(64 * 64 * 256), o = 0;
    CHECK(a && w && qcel_ref_check(&c, NULL) == 0);
    memset(a, -128, 64 * 64 * 256); memset(w, -128, 64 * 64 * 256);
    CHECK(qcel_ref_run(&c, a, w, &o) == 0 && o == 127);
    memset(w, 127, 64 * 64 * 256);                                                  /* and the negative end: -128*127*2^20 */
    CHECK(qcel_ref_run(&c, a, w, &o) == 0 && o == -128);
    free(a); free(w);
}

static void known(void)
{
    /* GEMM 2x2x3: in = [[1,2,3],[-4,5,-6]], wt = [[1,0],[0,1],[2,-1]] */
    int8_t in[6] = { 1, 2, 3, -4, 5, -6 }, wt[6] = { 1, 0, 0, 1, 2, -1 }, out[4];
    qcel_job g = job(QCEL_OP_GEMM, 2, 2, 3, 0, 0, 0, 6, 6, 4);
    CHECK(qcel_ref_check(&g, NULL) == 0 && qcel_ref_run(&g, in, wt, out) == 0);
    CHECK(out[0] == 7 && out[1] == -1 && out[2] == -16 && out[3] == 11);          /* 1+6=7, 2-3=-1, -4-12=-16, 5+6=11 */
    {
        int8_t a[3] = { 127, 127, 127 }, b[3] = { 127, 127, 127 }, o[1];
        qcel_job s = job(QCEL_OP_GEMM, 1, 1, 3, 0, 0, 0, 3, 3, 1);
        CHECK(qcel_ref_run(&s, a, b, o) == 0 && o[0] == 127);
        a[0] = a[1] = a[2] = -128;
        CHECK(qcel_ref_run(&s, a, b, o) == 0 && o[0] == -128);
    }
    {   /* RELU */
        int8_t a[4] = { -128, -1, 0, 127 }, o[4];
        qcel_job r = job(QCEL_OP_RELU, 0, 0, 0, 0, 0, 0, 4, 0, 4);
        CHECK(qcel_ref_run(&r, a, NULL, o) == 0 && o[0] == 0 && o[1] == 0 && o[2] == 0 && o[3] == 127);
    }
    {   /* CONV 3x3 input, 1 channel, 2x2 kernel, stride 1, one filter of ones: sums of 2x2 windows */
        int8_t a[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 }, w[4] = { 1, 1, 1, 1 }, o[4];
        qcel_job c = job(QCEL_OP_CONV, 3, 3, 1, 1, 2, 1, 9, 4, 4);
        CHECK(qcel_ref_check(&c, NULL) == 0 && qcel_ref_run(&c, a, w, o) == 0);
        CHECK(o[0] == 12 && o[1] == 16 && o[2] == 24 && o[3] == 28);
        c = job(QCEL_OP_CONV, 3, 3, 1, 1, 2, 2, 9, 4, 1);                        /* stride 2 leaves one window */
        CHECK(qcel_ref_check(&c, NULL) == 0 && qcel_ref_run(&c, a, w, o) == 0 && o[0] == 12);
    }
}

/* CONV the long way: im2col and a GEMM, to cross-check the direct loops on random shapes. */
static void conv_matches_gemm(void)
{
    unsigned it;
    for (it = 0; it < 3000; it++) {
        uint32_t H = 1 + rnd() % 9, W = 1 + rnd() % 9, Ci = 1 + rnd() % 4, Co = 1 + rnd() % 4, k = 1 + rnd() % 3, s = 1 + rnd() % 3;
        qcel_job c;
        static int8_t in[1024], wt[1024], out[1024], col[4096], wm[1024], ref[1024];   /* shapes here stay far below these */
        uint32_t ho, wo, K, r, oy, ox, ky, kx, ci, co;
        if (k > H || k > W) continue;
        ho = (H - k) / s + 1; wo = (W - k) / s + 1; K = k * k * Ci;
        c = job(QCEL_OP_CONV, H, W, Ci, Co, k, s, H * W * Ci, K * Co, ho * wo * Co);
        CHECK(qcel_ref_check(&c, NULL) == 0);
        CHECK(c.in_len <= sizeof in && c.wt_len <= sizeof wt && c.out_len <= sizeof out && (size_t)ho * wo * K <= sizeof col);
        for (r = 0; r < c.in_len; r++) in[r] = (int8_t)rnd();
        for (r = 0; r < c.wt_len; r++) wt[r] = (int8_t)rnd();
        for (oy = 0; oy < ho; oy++) for (ox = 0; ox < wo; ox++) for (ky = 0; ky < k; ky++) for (kx = 0; kx < k; kx++) for (ci = 0; ci < Ci; ci++)
            col[((size_t)(oy * wo + ox)) * K + (ky * k + kx) * Ci + ci] = in[((size_t)(oy * s + ky) * W + ox * s + kx) * Ci + ci];
        for (co = 0; co < Co; co++) for (r = 0; r < K; r++) wm[(size_t)r * Co + co] = wt[(size_t)co * K + r];       /* wt[Co][k][k][Ci] as [K][Co] */
        {
            qcel_job g = job(QCEL_OP_GEMM, ho * wo, Co, K, 0, 0, 0, ho * wo * K, K * Co, ho * wo * Co);
            CHECK(qcel_ref_run(&g, col, wm, ref) == 0);
        }
        CHECK(qcel_ref_run(&c, in, wt, out) == 0 && memcmp(out, ref, c.out_len) == 0);
    }
}

static void refusals(void)
{
    qcel_cost_params lim;
    qcel_job g = job(QCEL_OP_GEMM, 4, 4, 4, 0, 0, 0, 16, 16, 16), c;
    int8_t buf[16] = { 0 };
    memset(&lim, 0, sizeof lim);
    lim.max_tensor_bytes = 1u << 20; lim.max_dim = 4096; lim.max_macs = 1ull << 25;
    CHECK(qcel_ref_check(&g, &lim) == 0);
    c = g; c.in_len = 15; CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);                 /* each length must equal its shape */
    c = g; c.wt_len = 17; CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);
    c = g; c.out_len = 0; CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);
    c = g; c.d[0] = 0; CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);                    /* zero dimension */
    c = g; c.d[3] = 1; CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);                    /* unused dimension must be zero */
    c = g; c.op = 9; CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);
    c = job(QCEL_OP_GEMM, 4097, 1, 1, 0, 0, 0, 4097, 1, 4097); CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);   /* past max_dim */
    c = job(QCEL_OP_GEMM, 4096, 4096, 4096, 0, 0, 0, 0, 0, 0); CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);
    c = job(QCEL_OP_GEMM, 4096, 4096, 4096, 0, 0, 0, 4096u * 4096u, 4096u * 4096u, 4096u * 4096u); CHECK(qcel_ref_check(&c, &lim) == QCEL_E_BADDESC);  /* tensor and MAC limits */
    c = job(QCEL_OP_GEMM, 0xffffffffu, 0xffffffffu, 2, 0, 0, 0, 1, 1, 1); CHECK(qcel_ref_check(&c, NULL) == QCEL_E_BADDESC);   /* overflow, no limits */
    c = job(QCEL_OP_CONV, 4, 4, 1, 1, 5, 1, 16, 25, 1); CHECK(qcel_ref_check(&c, NULL) == QCEL_E_BADDESC);                   /* kernel bigger than input */
    c = job(QCEL_OP_CONV, 4, 4, 1, 1, 2, 0, 16, 4, 9); CHECK(qcel_ref_check(&c, NULL) == QCEL_E_BADDESC);                    /* stride 0 */
    c = job(QCEL_OP_CONV, 70000, 4, 1, 1, 2, 1, 280000, 4, 1); CHECK(qcel_ref_check(&c, NULL) == QCEL_E_BADDESC);            /* past u16 */
    c = job(QCEL_OP_RELU, 0, 0, 0, 0, 0, 0, 4, 1, 4); CHECK(qcel_ref_check(&c, NULL) == QCEL_E_BADDESC);                     /* RELU takes no weights */
    c = job(QCEL_OP_RELU, 0, 0, 0, 0, 0, 0, 4, 0, 3); CHECK(qcel_ref_check(&c, NULL) == QCEL_E_BADDESC);
    c = job(QCEL_OP_RELU, 0, 0, 0, 0, 0, 0, 0, 0, 0); CHECK(qcel_ref_check(&c, NULL) == QCEL_E_BADDESC);
    CHECK(qcel_ref_check(NULL, NULL) == QCEL_E_BADDESC);
    c = g; c.in_len = 3;                                                                    /* a bad job writes nothing */
    memset(buf, 0x55, sizeof buf);
    CHECK(qcel_ref_run(&c, buf, buf, buf) == 1 && buf[0] == 0x55);
    CHECK(qcel_ref_run(&g, NULL, buf, buf) == 1);
}

int main(void)
{
    known();
    wide_sum();
    conv_matches_gemm();
    refusals();
    printf("refops: ok (hand-computed GEMM, saturation, RELU, CONV; 3000 random CONV shapes against im2col + GEMM; refusals)\n");
    return 0;
}
