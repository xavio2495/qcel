/*
 * rogue-client refusals | dma: a hostile client, for the demo and the regression suite.
 *
 *   refusals  names another context's buffer, asks for an oversized job and sends a truncated payload.
 *             Each must be refused with its own error and leave the server serving.
 *   dma       (test hooks only) has the device attempt a write into another context's buffer while the
 *             rogue's job is in flight. With confinement the write is blocked, the victim's buffer is
 *             intact and the rogue's context is killed; exit 0 means exactly that.
 */
#include <inttypes.h>
#include <sys/uio.h>
#include "../tests/target/qtest.h"

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("ROGUE %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static int refusals(int rogue, int victim)
{
    struct qbuf mine, mine2, mine3, theirs;
    qcel_submit_t r;
    iov_t iov[1];
    char msg[64];
    int rc;

    if (qbuf_new(rogue, &mine, 1u << 20) || qbuf_new(rogue, &mine2, 1u << 20) || qbuf_new(rogue, &mine3, 1u << 20) ||
        qbuf_new(victim, &theirs, 4096)) { printf("ROGUE setup: FAIL\n"); return 2; }

    relu_req(&r, &theirs, &mine, 64);                   /* input is the victim's buffer */
    rc = qcel_submit(rogue, &r);
    snprintf(msg, sizeof msg, "rc %d (%s)", rc, strerror(rc));
    report("foreign-buffer", rc == EPERM, msg);

    memset(&r, 0, sizeof r);                            /* 1024^3 GEMM: far more work than the cap allows */
    r.op = QCEL_OP_GEMM_INT8;
    r.in.buf_id = mine.id; r.in.len = 1u << 20; r.wt.buf_id = mine2.id; r.wt.len = 1u << 20; r.out.buf_id = mine3.id; r.out.len = 1u << 20;
    r.dims[0] = r.dims[1] = r.dims[2] = 1024;
    rc = qcel_submit(rogue, &r);
    snprintf(msg, sizeof msg, "rc %d (%s)", rc, strerror(rc));
    report("oversized-job", rc == E2BIG, msg);

    relu_req(&r, &mine, &mine, 64);                     /* only the first 24 bytes of the payload are sent */
    r.hdr.abi_major = QCEL_ABI_MAJOR; r.hdr.size = sizeof r;
    SETIOV(&iov[0], &r, 24);
    rc = devctlv(rogue, DCMD_QCEL_SUBMIT, 1, 0, iov, NULL, NULL);
    snprintf(msg, sizeof msg, "rc %d (%s)", rc, strerror(rc));
    report("truncated-payload", rc == EINVAL, msg);

    {   int ok;
        struct qbuf a, b;
        report("server-still-serving", qbuf_new(victim, &a, 4096) == 0 && qbuf_new(victim, &b, 4096) == 0 &&
               run_relu(victim, &a, &b, &ok) == QCEL_E_OK && ok, "");
    }
    return failures != 0;
}

#ifdef QCEL_TEST_HOOKS
static int dma(int rogue, int victim)
{
    struct qbuf theirs, in, out;
    qcel_submit_t r;
    qcel_wait_t w;
    off64_t pa;
    size_t contig;
    unsigned i, damaged = 0;
    int rc;

    if (qbuf_new(victim, &theirs, 4096) || qbuf_new(rogue, &in, 4096) || qbuf_new(rogue, &out, 4096)) return 2;
    memset(theirs.mem, 0xAB, 4096);
    if (mem_offset64(theirs.mem, NOFD, 4096, &pa, &contig) != 0) return 2; /* where the victim's page really is */
    if (qcel_test(rogue, QCEL_TEST_DMA_OOB, (uint64_t)pa)) return 2;        /* the next job also writes there */
    relu_req(&r, &in, &out, 64);
    if (qcel_submit(rogue, &r) || wait_bounded(rogue, r.job_id, &w)) return 2;
    for (i = 0; i < 64; i++) damaged += (uint8_t)theirs.mem[i] != 0xAB;
    printf("ROGUE info: rogue job status %u, victim bytes changed %u of 64\n", w.status, damaged);
    report("victim-buffer-intact", damaged == 0, "");
    relu_req(&r, &in, &out, 64);
    rc = qcel_submit(rogue, &r);
    report("rogue-context-killed", rc == ECANCELED || w.status == QCEL_E_CTX_KILLED || w.status == QCEL_E_DMA, "");
    report("rogue-context-refused-further-work", rc == ECANCELED, "");
    return failures != 0;
}
#endif

int main(int argc, char **argv)
{
    int rogue, victim;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2 || qcel_open("/dev/qcel/0", &rogue) || qcel_open("/dev/qcel/0", &victim)) {
        fprintf(stderr, "usage: rogue-client refusals|dma\n");
        return 2;
    }
    if (!strcmp(argv[1], "refusals")) return refusals(rogue, victim);
#ifdef QCEL_TEST_HOOKS
    if (!strcmp(argv[1], "dma")) return dma(rogue, victim);
#endif
    fprintf(stderr, "rogue-client: unknown mode\n");
    return 2;
}
