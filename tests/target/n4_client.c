/*
 * One client binary for every device behind the driver: runs GEMM, CONV and RELU jobs of several shapes, with eight jobs
 * in flight at once, and checks every result bit for bit against the portable reference. It passes against simnpu and
 * against the rpc-accel development plug-in, unchanged. Nothing here depends on elapsed time or on completion order.
 *   n4_client            prints "N4 <check>: PASS|FAIL" lines; exit 0 only if all pass
 */
#include "qtest.h"
#include "../../core/cost.c"
#include "../../core/refops.c"

#define NBUF 8

static unsigned long long rs = 0x9e3779b97f4a7c15ull;
static unsigned long long rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static int fails;
static void report(const char *name, int ok, const char *detail)
{
    printf("N4 %s: %s %s\n", name, ok ? "PASS" : "FAIL", detail);
    fails += !ok;
}

struct job { qcel_submit_t r; qcel_job j; uint8_t want[1 << 16]; };

/* Fills the operand buffers with data for the job, asks the reference for the answer, and builds the request. */
/* The three buffers are made once (a context may hold only a few) and each job in flight uses its own 8 KiB slot of them. */
#define SLOT 8192u
static struct qbuf B_in, B_wt, B_out;

static int build(struct job *x, unsigned slot, uint16_t op, const uint32_t *d, uint32_t il, uint32_t wl, uint32_t ol, int extreme)
{
    unsigned i;
    int8_t *in = B_in.mem + slot * SLOT, *wt = B_wt.mem + slot * SLOT, *out = B_out.mem + slot * SLOT;
    memset(&x->r, 0, sizeof x->r);
    memset(&x->j, 0, sizeof x->j);
    x->j.op = op; x->j.in_len = il; x->j.wt_len = wl; x->j.out_len = ol;
    for (i = 0; i < 6; i++) x->j.d[i] = d[i];
    if (il > SLOT || wl > SLOT || ol > SLOT) return -1;
    for (i = 0; i < il; i++) in[i] = (int8_t)(extreme ? 127 : rnd());
    for (i = 0; i < wl; i++) wt[i] = (int8_t)(extreme ? 127 : rnd());
    memset(out, 0x5a, ol);
    if (qcel_ref_run(&x->j, in, wt, (int8_t *)x->want)) return -1;
    x->r.op = op == QCEL_OP_GEMM ? QCEL_OP_GEMM_INT8 : op == QCEL_OP_CONV ? QCEL_OP_CONV_INT8 : QCEL_OP_RELU_INT8;
    x->r.in.buf_id = B_in.id; x->r.in.len = il; x->r.in.off = slot * SLOT;
    x->r.wt.buf_id = B_wt.id; x->r.wt.len = wl; x->r.wt.off = slot * SLOT;
    x->r.out.buf_id = B_out.id; x->r.out.len = ol; x->r.out.off = slot * SLOT;
    for (i = 0; i < 6; i++) x->r.dims[i] = d[i];
    return 0;
}

static int one(int fd, const char *name, uint16_t op, const uint32_t *d, uint32_t il, uint32_t wl, uint32_t ol, int extreme)
{
    static struct job x;
    qcel_wait_t w;
    char msg[96];
    int ok = 0;
    if (build(&x, 0, op, d, il, wl, ol, extreme) == 0 && qcel_submit(fd, &x.r) == 0 && wait_bounded(fd, x.r.job_id, &w) == 0) {
        ok = w.status == QCEL_E_OK && memcmp(B_out.mem, x.want, ol) == 0;
        snprintf(msg, sizeof msg, "status %u", (unsigned)w.status);
    } else snprintf(msg, sizeof msg, "submit or wait failed");
    report(name, ok, msg);
    return ok;
}

/* Eight jobs of different kinds at once, each in its own slot. */
static void many(int fd)
{
    static struct job x[NBUF];
    unsigned i, bad = 0, sent = 0;
    qcel_wait_t w;
    for (i = 0; i < NBUF; i++) {
        uint32_t d[6] = { 0 }, il, wl, ol;
        uint16_t op;
        if (i % 3 == 0) { op = QCEL_OP_GEMM; d[0] = 8 + i; d[1] = 7; d[2] = 16 + i; il = d[0] * d[2]; wl = d[2] * d[1]; ol = d[0] * d[1]; }
        else if (i % 3 == 1) { op = QCEL_OP_CONV; d[0] = 9; d[1] = 9 + i; d[2] = 2; d[3] = 3; d[4] = 3; d[5] = 1 + i % 2;
                               il = d[0] * d[1] * d[2]; wl = d[4] * d[4] * d[2] * d[3]; ol = ((d[0] - d[4]) / d[5] + 1) * ((d[1] - d[4]) / d[5] + 1) * d[3]; }
        else { op = QCEL_OP_RELU; il = 300 + i; wl = 0; ol = il; }
        if (build(&x[i], i, op, d, il, wl, ol, 0)) { report("eight-in-flight", 0, "reference"); return; }
    }
    for (i = 0; i < NBUF; i++) { if (qcel_submit(fd, &x[i].r)) { bad++; break; } sent++; }
    for (i = 0; i < sent; i++) {
        if (wait_bounded(fd, x[i].r.job_id, &w) || w.status != QCEL_E_OK || memcmp(B_out.mem + i * SLOT, x[i].want, x[i].j.out_len)) bad++;
    }
    report("eight-in-flight", bad == 0 && sent == NBUF, "");
}

int main(void)
{
    int fd;
    uint32_t g1[6] = { 16, 16, 32, 0, 0, 0 }, g2[6] = { 1, 1, 64, 0, 0, 0 }, g3[6] = { 31, 5, 7, 0, 0, 0 };
    uint32_t c1[6] = { 12, 12, 3, 4, 3, 1 }, c2[6] = { 13, 11, 2, 3, 3, 2 }, c3[6] = { 8, 8, 1, 1, 8, 1 };
    uint32_t z[6] = { 0 };
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd)) { printf("N4 setup: FAIL no /dev/qcel/0\n"); return 2; }
    if (qbuf_new(fd, &B_in, NBUF * SLOT) || qbuf_new(fd, &B_wt, NBUF * SLOT) || qbuf_new(fd, &B_out, NBUF * SLOT)) { printf("N4 setup: FAIL buffers\n"); return 2; }
    one(fd, "gemm-16x16x32", QCEL_OP_GEMM, g1, 16 * 32, 32 * 16, 16 * 16, 0);
    one(fd, "gemm-row-vector", QCEL_OP_GEMM, g2, 64, 64, 1, 0);
    one(fd, "gemm-odd-shape", QCEL_OP_GEMM, g3, 31 * 7, 7 * 5, 31 * 5, 0);
    one(fd, "gemm-saturates-high", QCEL_OP_GEMM, g2, 64, 64, 1, 1);
    one(fd, "conv-3x3-stride-1", QCEL_OP_CONV, c1, 12 * 12 * 3, 3 * 3 * 3 * 4, 10 * 10 * 4, 0);
    one(fd, "conv-3x3-stride-2", QCEL_OP_CONV, c2, 13 * 11 * 2, 3 * 3 * 2 * 3, 6 * 5 * 3, 0);
    one(fd, "conv-kernel-as-big-as-input", QCEL_OP_CONV, c3, 64, 64, 1, 0);
    one(fd, "relu-256", QCEL_OP_RELU, z, 256, 0, 256, 0);
    many(fd);
    printf("N4 result: %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
