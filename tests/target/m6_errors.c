/*
 * A3: every typed completion status is produced by a test. Needs the server built with test hooks and the
 * device with fault-inject=on. One "A3 <status>: PASS|FAIL" line each; exit 0 only if all pass.
 */
#include "qtest.h"

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("A3 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

/* Arms one forced failure, runs one job, and returns its status. */
static int forced(int fd, uint32_t kind, uint64_t arg, const struct qbuf *in, const struct qbuf *out)
{
    int rc = qcel_test(fd, kind, arg);
    if (rc) { printf("A3 setup: test hook %u refused (%d)\n", kind, rc); return -2; }
    return run_relu(fd, in, out, NULL);
}

int main(void)
{
    int fd, st, ok, round;
    struct qbuf in, out;
    char msg[64];

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd) || qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096)) { printf("A3 setup: FAIL\n"); return 2; }

    st = run_relu(fd, &in, &out, &ok);
    report("QCEL_E_OK", st == QCEL_E_OK && ok, "baseline job correct");

    st = forced(fd, QCEL_TEST_BAD_DESC, 0, &in, &out);
    snprintf(msg, sizeof msg, "status %d", st);
    report("QCEL_E_BADDESC", st == QCEL_E_BADDESC, msg);

    st = forced(fd, QCEL_TEST_BUDGET_ONE, 0, &in, &out);
    snprintf(msg, sizeof msg, "status %d", st);
    report("QCEL_E_BUDGET", st == QCEL_E_BUDGET, msg);

    {   /* a context whose job makes the device DMA out of bounds is killed by the confinement layer, so this
           step has a context of its own and the others carry on */
        int dfd;
        struct qbuf din, dout;
        if (qcel_open("/dev/qcel/0", &dfd) || qbuf_new(dfd, &din, 4096) || qbuf_new(dfd, &dout, 4096)) { printf("A3 setup: FAIL\n"); return 2; }
        st = forced(dfd, QCEL_TEST_DMA_OOB, 0x7000000000ull, &din, &dout); /* far beyond RAM */
        snprintf(msg, sizeof msg, "status %d", st);
        report("QCEL_E_DMA", st == QCEL_E_DMA, msg);
    }

    st = forced(fd, QCEL_TEST_HANG, 0, &in, &out);
    snprintf(msg, sizeof msg, "status %d", st);
    report("QCEL_E_RESET", st == QCEL_E_RESET, msg);

    st = run_relu(fd, &in, &out, &ok);
    report("device-usable-after-failures", st == QCEL_E_OK && ok, "");

    /* CTX_KILLED: a context killed with work queued; retried on fresh contexts until a job is caught queued */
    ok = 0;
    for (round = 0; round < 50 && !ok; round++) {
        int kfd, i, killed = 0, n = 0;
        uint64_t ids[24];
        struct qbuf gi, gw, go;
        qcel_submit_t r;
        qcel_wait_t w;
        if (qcel_open("/dev/qcel/0", &kfd) || qbuf_new(kfd, &gi, 65536) || qbuf_new(kfd, &gw, 65536) || qbuf_new(kfd, &go, 65536)) break;
        for (i = 0; i < 24; i++) {
            memset(&r, 0, sizeof r);
            r.op = QCEL_OP_GEMM_INT8;
            r.in.buf_id = gi.id; r.in.len = 65536; r.wt.buf_id = gw.id; r.wt.len = 65536; r.out.buf_id = go.id; r.out.len = 65536;
            r.dims[0] = r.dims[1] = r.dims[2] = 256;
            if (qcel_submit(kfd, &r)) break;
            ids[n++] = r.job_id;
        }
        if (qcel_test(kfd, QCEL_TEST_KILL_SELF, 0)) break;
        for (i = 0; i < n; i++) if (wait_bounded(kfd, ids[i], &w) == 0 && w.status == QCEL_E_CTX_KILLED) killed++;
        memset(&r, 0, sizeof r);
        r.op = QCEL_OP_GEMM_INT8; r.in.buf_id = gi.id; r.in.len = 65536; r.wt.buf_id = gw.id; r.wt.len = 65536;
        r.out.buf_id = go.id; r.out.len = 65536; r.dims[0] = r.dims[1] = r.dims[2] = 256;
        ok = killed > 0 && qcel_submit(kfd, &r) == ECANCELED;
        close(kfd);
    }
    report("QCEL_E_CTX_KILLED", ok, "queued jobs of a killed context, and no new work accepted");
    st = run_relu(fd, &in, &out, &ok);
    report("other-context-unaffected", st == QCEL_E_OK && ok, "");

    printf("A3 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
