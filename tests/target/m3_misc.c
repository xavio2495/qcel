/*
 * M3 negative and lifecycle checks: truncated payloads, foreign buffers, cancel, and cleanup after a client dies.
 * One "M3 <check>: PASS|FAIL" line each.
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../../lib/libqcel.c"

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("M3 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static int shared(uint64_t size)
{
    int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) return -1;
    return fd;
}

static void relu(qcel_submit_t *r, uint32_t in, uint32_t out, uint32_t len)
{
    memset(r, 0, sizeof *r);
    r->op = QCEL_OP_RELU_INT8;
    r->in.buf_id = in; r->in.len = len;
    r->out.buf_id = out; r->out.len = len;
}

/* A child that imports buffers, queues jobs and dies without waiting. */
static void orphan_child(void)
{
    int fd, i;
    uint32_t id[8];
    qcel_submit_t r;
    if (qcel_open("/dev/qcel/0", &fd)) _exit(2);
    for (i = 0; i < 8; i++) { int s = shared(4096); if (s < 0 || qcel_import(fd, s, 4096, &id[i])) _exit(3); }
    for (i = 0; i < 6; i++) { relu(&r, id[0], id[1], 256); if (qcel_submit(fd, &r)) _exit(4); }
    _exit(0);
}

int main(void)
{
    int a, b, rc, i, st, s1, s2, s3;
    uint32_t ia, ib, ic, jb;
    qcel_submit_t r;
    char msg[96];
    uint64_t ids[24];
    unsigned canceled = 0, busy = 0;
    int n_sub = 0, round, bad = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &a) || qcel_open("/dev/qcel/0", &b)) { printf("M3 setup: FAIL open\n"); return 2; }
    s1 = shared(4096); s2 = shared(4096); s3 = shared(4096);
    if (qcel_import(a, s1, 4096, &ia) || qcel_import(a, s2, 4096, &ib) || qcel_import(b, s3, 4096, &jb)) {
        printf("M3 setup: FAIL import\n");
        return 2;
    }

    /* truncated SUBMIT: only the header and a few bytes are sent, the rest of the buffer is stale */
    relu(&r, ia, ib, 64);
    r.hdr.abi_major = QCEL_ABI_MAJOR; r.hdr.size = sizeof r;
    {   iov_t siov[1];
        SETIOV(&siov[0], &r, 24);
        rc = devctlv(a, DCMD_QCEL_SUBMIT, 1, 0, siov, NULL, NULL);
    }
    snprintf(msg, sizeof msg, "rc %d", rc);
    report("truncated-submit-refused", rc == EINVAL, msg);
    r.hdr.abi_major = 9;
    rc = devctl(a, DCMD_QCEL_SUBMIT, &r, sizeof r, NULL);
    report("bad-abi-refused", rc == EINVAL, "");
    relu(&r, ia, ib, 64);
    r.reserved0 = 1;
    report("reserved-field-refused", qcel_submit(a, &r) == EINVAL, "");

    /* ownership: b cannot use a's buffer or release it */
    relu(&r, ia, jb, 64);
    rc = qcel_submit(b, &r);
    snprintf(msg, sizeof msg, "rc %d", rc);
    report("foreign-buffer-refused", rc == EPERM, msg);
    report("foreign-release-refused", qcel_release(b, ia) == ENOENT, "");
    relu(&r, ia, ib, 9999);
    report("out-of-range-refused", qcel_submit(a, &r) == ERANGE, "");
    report("bad-import-size", qcel_import(a, s1, 100, &ic) == EINVAL && qcel_import(a, s1, 1u << 30, &ic) == EINVAL, "");

    /* cancel: flood with big jobs (256^3 GEMM), then cancel from the back; queued ones go, running ones say EBUSY */
    {
        uint32_t gi, gw, go;
        int gs1 = shared(65536), gs2 = shared(65536), gs3 = shared(65536);
        if (qcel_import(a, gs1, 65536, &gi) || qcel_import(a, gs2, 65536, &gw) || qcel_import(a, gs3, 65536, &go)) {
            printf("M3 setup: FAIL import for cancel\n");
            return 2;
        }
        /* The first job of each round hangs the device (test hook), so the rest wait in the driver's queue until the
           watchdog resets it: the cancels find queued jobs however fast the device or slow the guest. Retried in case
           the reset still lands first. */
        for (round = 0; round < 50 && canceled == 0 && !bad; round++) {
        if (qcel_test(a, QCEL_TEST_HANG, 0)) { printf("M3 cancel setup: HANG hook refused\n"); return 2; }
        for (i = 0; i < 24; i++) {
            memset(&r, 0, sizeof r);
            r.op = QCEL_OP_GEMM_INT8;
            r.in.buf_id = gi; r.in.len = 65536;
            r.wt.buf_id = gw; r.wt.len = 65536;
            r.out.buf_id = go; r.out.len = 65536;
            r.dims[0] = r.dims[1] = r.dims[2] = 256;
            if ((rc = qcel_submit(a, &r)) != 0) { printf("M3 cancel setup: submit rc %d at %d\n", rc, i); break; }
            ids[i] = r.job_id;
        }
        n_sub = i;
        for (i = n_sub - 1; i >= 0; i--) {
            rc = qcel_cancel(a, ids[i]);
            if (rc == 0) {
                qcel_wait_t w;
                canceled++;
                if (qcel_wait(a, ids[i], &w) != ENOENT) bad = 1; /* a cancelled job must be gone */
            } else if (rc == EBUSY) busy++;
        }
        for (i = 0; i < n_sub; i++) { qcel_wait_t w; (void)qcel_wait(a, ids[i], &w); } /* reap the survivors */
        }
    }
    snprintf(msg, sizeof msg, "%u cancelled, %u already on the device", canceled, busy);
    report("cancel", canceled > 0 && !bad, msg);

    /* a client that dies with jobs queued and buffers imported must not leak them */
    rc = 0;
    for (i = 0; i < 30; i++) {
        pid_t p = fork();
        if (p == 0) orphan_child();
        if (p < 0 || waitpid(p, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) { rc = i + 1; break; }
    }
    snprintf(msg, sizeof msg, "failed at child %d", rc);
    report("dead-client-cleanup", rc == 0, rc ? msg : "30 clients x 8 buffers, the table holds 64");
    {   uint32_t again; int s = shared(4096);
        report("import-after-cleanup", s >= 0 && qcel_import(b, s, 4096, &again) == 0, "");
    }
    printf("M3 misc result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
