#include "../../core/validator.h"
#include <stdio.h>
#include <stdlib.h>

#include "check.h"
#define CAP 1000000u

static uint64_t rs = 0x9E3779B97F4A7C15ULL;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
/* mix of small values and edge values */
static uint32_t pick(void)
{
    static const uint32_t e[] = { 0, 1, 2, 3, 0x7fffffffu, 0x80000000u, 0xffffffffu };
    uint64_t r = rnd();
    return (r & 1) ? e[(r >> 1) % 7] : (uint32_t)((r >> 8) % 40);
}

static int owned_and_inside(const qcel_bufs *t, uint32_t ctx, const qcel_ref *r)
{
    unsigned i;
    for (i = 0; i < QCEL_MAX_BUFS; i++)
        if (t->bufs[i].used && t->bufs[i].id == r->buf_id)
            return t->bufs[i].ctx == ctx && r->off <= t->bufs[i].size &&
                   r->len <= t->bufs[i].size - r->off;
    return 0;
}

int main(void)
{
    qcel_bufs t;
    qcel_cost_params p = { 4, 8, 100, 1000, 2, 0, 0, 0 };
    qcel_subreq s = { QCEL_OP_GEMM, { 1, 0, 24 }, { 2, 0, 30 }, { 3, 0, 20 }, { 4, 5, 6, 0, 0, 0 } };
    uint64_t est = 7;
    unsigned n, ok = 0, bad = 0;

    qcel_bufs_init(&t);
    CHECK(qcel_bufs_add(&t, 1, 10, 100) == 0);
    CHECK(qcel_bufs_add(&t, 2, 10, 100) == 0);
    CHECK(qcel_bufs_add(&t, 3, 10, 100) == 0);
    CHECK(qcel_bufs_add(&t, 4, 11, 100) == 0);
    CHECK(qcel_bufs_add(&t, 3, 10, 100) == QCEL_E_EXIST);
    CHECK(qcel_bufs_add(&t, 9, 10, 0) == QCEL_E_INVAL);

    CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_OK && est == 130);
    CHECK(qcel_validate_submit(&t, 10, &s, &p, 129, &est) == QCEL_E_2BIG);
    CHECK(qcel_validate_submit(&t, 11, &s, &p, CAP, &est) == QCEL_E_PERM); /* foreign */
    s.in.buf_id = 99; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_PERM);
    s.in.buf_id = 1; s.in.off = 80; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_RANGE);
    s.in.off = UINT64_MAX; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_RANGE);
    s.in.off = 0; s.in.len = 25; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_DIMS);
    s.in.len = 24; s.d[0] = 0; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_DIMS);
    s.d[0] = 4; s.op = 77; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_INVAL);
    CHECK(qcel_validate_submit(NULL, 10, &s, &p, 1, &est) == QCEL_E_INVAL);
    CHECK(qcel_validate_submit(&t, 10, NULL, &p, 1, &est) == QCEL_E_INVAL);
    CHECK(qcel_validate_submit(&t, 10, &s, NULL, 1, &est) == QCEL_E_INVAL);
    CHECK(qcel_validate_submit(&t, 10, &s, &p, 1, NULL) == QCEL_E_INVAL);
    s.op = QCEL_OP_GEMM;
    /* context ids are 64 bits: forced across the 32-bit boundary no id repeats, and an id that only shares its low half with a live
       client's is a stranger to the validator */
    {
        qcel_ctx_id_t counter = 0, id, first, prev, alias;
        qcel_bufs w;
        qcel_subreq g = { QCEL_OP_GEMM, { 1, 0, 24 }, { 2, 0, 30 }, { 3, 0, 20 }, { 4, 5, 6, 0, 0, 0 } };
        int k;
        CHECK(sizeof(qcel_ctx_id_t) == 8);
        first = qcel_ctx_id_next(&counter);
        CHECK(first == 1);
        counter = (qcel_ctx_id_t)UINT32_MAX - 2;                 /* three before the old 32-bit wrap */
        prev = counter;
        for (k = 0; k < 8; k++) {
            id = qcel_ctx_id_next(&counter);
            CHECK(id == prev + 1 && id != 0 && id != first);
            prev = id;
        }
        CHECK(prev > UINT32_MAX);
        alias = first + ((qcel_ctx_id_t)1 << 32);                /* what a wrapped 32-bit counter would have given a new client */
        CHECK(alias != first && (uint32_t)alias == (uint32_t)first);
        qcel_bufs_init(&w);
        CHECK(qcel_bufs_add(&w, 1, first, 100) == 0 && qcel_bufs_add(&w, 2, first, 100) == 0 && qcel_bufs_add(&w, 3, first, 100) == 0);
        CHECK(qcel_validate_submit(&w, first, &g, &p, CAP, &est) == QCEL_OK);
        CHECK(qcel_validate_submit(&w, alias, &g, &p, CAP, &est) == QCEL_E_PERM);
        counter = UINT64_MAX;
        CHECK(qcel_ctx_id_next(&counter) == 0 && counter == UINT64_MAX);   /* used up: refuses, never wraps onto a live id */
        CHECK(qcel_ctx_id_next(NULL) == 0);
    }
    /* device limits: 0 = unknown = unchecked */
    {
        qcel_cost_params q = p;
        s.in.buf_id = 2;
        q.max_tensor_bytes = 23; CHECK(qcel_validate_submit(&t, 10, &s, &q, CAP, &est) == QCEL_E_2BIG);
        q.max_tensor_bytes = 30; CHECK(qcel_validate_submit(&t, 10, &s, &q, CAP, &est) == QCEL_OK);
        q = p; q.max_dim = 5; CHECK(qcel_validate_submit(&t, 10, &s, &q, CAP, &est) == QCEL_E_DIMS);
        q.max_dim = 6; CHECK(qcel_validate_submit(&t, 10, &s, &q, CAP, &est) == QCEL_OK);
        q = p; q.max_macs = 119; CHECK(qcel_validate_submit(&t, 10, &s, &q, CAP, &est) == QCEL_E_2BIG);
        q.max_macs = 120; CHECK(qcel_validate_submit(&t, 10, &s, &q, CAP, &est) == QCEL_OK);
    }
    /* unused GEMM dims must be zero */
    s.in.buf_id = 2; s.d[3] = 1; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_DIMS);
    s.d[3] = 0;
    /* CONV 6x6x2 -> 3 out ch, k3 s1: in 72, wt 54, out 48 */
    {
        qcel_subreq c = { QCEL_OP_CONV, { 2, 0, 72 }, { 3, 0, 54 }, { 3, 0, 48 }, { 6, 6, 2, 3, 3, 1 } };
        qcel_bufs_init(&t);
        CHECK(qcel_bufs_add(&t, 2, 10, 10000000) == 0 && qcel_bufs_add(&t, 3, 10, 10000000) == 0);
        CHECK(qcel_validate_submit(&t, 10, &c, &p, CAP, &est) == QCEL_OK);
        c.d[5] = 0; CHECK(qcel_validate_submit(&t, 10, &c, &p, CAP, &est) == QCEL_E_DIMS);
        c.d[5] = 1; c.d[4] = 7; CHECK(qcel_validate_submit(&t, 10, &c, &p, CAP, &est) == QCEL_E_DIMS);
        /* 65536-wide input: legal in u32 arithmetic but not in the descriptor */
        c.d[4] = 3; c.d[0] = 65536; c.in.len = 65536u * 6 * 2;
        c.out.len = (65536 - 3 + 1) * 4 * 3;
        CHECK(qcel_validate_submit(&t, 10, &c, &p, CAP, &est) == QCEL_E_DIMS);
        qcel_bufs_init(&t);
        CHECK(qcel_bufs_add(&t, 1, 10, 100) == 0 && qcel_bufs_add(&t, 2, 10, 100) == 0);
        CHECK(qcel_bufs_add(&t, 3, 10, 100) == 0 && qcel_bufs_add(&t, 4, 11, 100) == 0);
    }
    /* RELU: all dims zero */
    s.d[0] = 1; s.op = QCEL_OP_RELU; s.in.buf_id = 2; s.in.len = 10; s.out.len = 10; s.wt.len = 0;
    CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_DIMS);
    s.d[0] = s.d[1] = s.d[2] = 0;
    /* RELU */
    s.op = QCEL_OP_RELU; s.in.buf_id = 2; s.in.len = 10; s.out.len = 10; s.wt.len = 0;
    CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_OK);
    s.out.len = 11; CHECK(qcel_validate_submit(&t, 10, &s, &p, CAP, &est) == QCEL_E_DIMS);

    /* random submits: whatever is accepted must be owned and inside */
    for (n = 0; n < 200000; n++) {
        uint32_t ctx = 10 + (uint32_t)(rnd() & 1);
        qcel_subreq r;
        int rc;
        uint32_t i;
        r.op = (uint16_t)(rnd() % 5);
        r.in.buf_id = 1 + (uint32_t)(rnd() % 5); r.wt.buf_id = 1 + (uint32_t)(rnd() % 5); r.out.buf_id = 1 + (uint32_t)(rnd() % 5);
        r.in.off = pick() % 120; r.wt.off = pick() % 120; r.out.off = pick() % 120;
        if (rnd() % 50 == 0) r.in.off = UINT64_MAX - pick();
        r.in.len = pick(); r.wt.len = pick(); r.out.len = pick();
        for (i = 0; i < 6; i++) r.d[i] = pick();
        if (rnd() & 1) { /* consistent GEMM, then sometimes one field is perturbed */
            uint32_t m = 1 + (uint32_t)(rnd() % 4), nn = 1 + (uint32_t)(rnd() % 4), k = 1 + (uint32_t)(rnd() % 4);
            r.op = QCEL_OP_GEMM; r.d[0] = m; r.d[1] = nn; r.d[2] = k;
            r.in.len = m * k; r.wt.len = k * nn; r.out.len = m * nn;
            r.in.off = rnd() % 90; r.wt.off = rnd() % 90; r.out.off = rnd() % 90;
            if (rnd() % 4 == 0) r.in.len += (uint32_t)(rnd() % 3);
            if (rnd() % 8 == 0) r.in.off = 95 + rnd() % 10;
        }
        if (rnd() % 4 == 0) { /* consistent CONV, dims sometimes beyond u16 or with stray zeros */
            uint32_t h = 1 + (uint32_t)(rnd() % 6), w = 1 + (uint32_t)(rnd() % 6), ci = 1 + (uint32_t)(rnd() % 2);
            uint32_t co = 1 + (uint32_t)(rnd() % 2), k = 1 + (uint32_t)(rnd() % 3), st = 1 + (uint32_t)(rnd() % 2);
            uint32_t ho, wo;
            r.op = QCEL_OP_CONV;
            r.d[0] = h; r.d[1] = w; r.d[2] = ci; r.d[3] = co; r.d[4] = k; r.d[5] = st;
            ho = k <= h ? (h - k) / st + 1 : 0; wo = k <= w ? (w - k) / st + 1 : 0;
            r.in.len = h * w * ci; r.wt.len = k * k * ci * co; r.out.len = ho * wo * co;
            r.in.off = rnd() % 60; r.wt.off = rnd() % 60; r.out.off = rnd() % 60;
            if (rnd() % 8 == 0) r.d[rnd() % 6] = 65536 + (uint32_t)(rnd() % 3);
        }
        est = 0;
        rc = qcel_validate_submit(&t, ctx, &r, &p, CAP, &est);
        if (rc == QCEL_OK) {
            ok++;
            CHECK(est <= CAP);
            CHECK(owned_and_inside(&t, ctx, &r.in) && owned_and_inside(&t, ctx, &r.out));
            if (r.op == QCEL_OP_CONV) for (i = 0; i < 6; i++) CHECK(r.d[i] >= 1 && r.d[i] <= 65535);
            if (r.op == QCEL_OP_GEMM) CHECK(r.d[3] == 0 && r.d[4] == 0 && r.d[5] == 0);
            if (r.op == QCEL_OP_RELU) for (i = 0; i < 6; i++) CHECK(r.d[i] == 0);
            if (r.op != QCEL_OP_RELU) CHECK(owned_and_inside(&t, ctx, &r.wt));
        } else {
            bad++;
            CHECK(rc < 0 && est == 0);
        }
    }
    CHECK(ok > 0 && bad > 0);
    printf("validator: ok (%u accepted, %u refused of 200000 random submits)\n", ok, bad);
    return 0;
}
