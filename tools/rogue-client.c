/*
 * rogue-client refusals | dma: a hostile client, for the demo and the regression suite.
 *
 *   refusals  names another context's buffer, asks for an oversized job and sends a truncated payload.
 *             Each must be refused with its own error and leave the server serving.
 *   dma       (test hooks only) has the device attempt a write into another context's buffer while the
 *             rogue's job is in flight. With confine = strict the write is blocked, the victim's buffer is
 *             intact and the rogue's context is killed; exit 0 means exactly that.
 *   dma open  the same attempt under confine = open-contexts: the victim's buffer is inside the window, so the
 *             device reaches it and nothing is killed. Exit 0 means exactly that: the documented limit of one
 *             requester ID per device, shown rather than hidden.
 *   escape N  (test hooks only) N times: the device writes to memory no client imported. The write must be
 *             blocked and reported, the rogue's context killed, an honest client's jobs before and after
 *             must complete, and its completion count must keep rising.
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
static int dma(int rogue, int victim, int open)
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
    relu_req(&r, &in, &out, 64);
    rc = qcel_submit(rogue, &r);
    if (open) {
        /* inside the window the device may write anywhere in it: this is what open-contexts means */
        report("open-contexts-device-reached-victim", damaged == 64, "");
        report("open-contexts-nothing-killed", rc == 0 && w.status == QCEL_E_OK, "");
        if (rc == 0) { qcel_wait_t w2; (void)wait_bounded(rogue, r.job_id, &w2); }
        return failures != 0;
    }
    report("victim-buffer-intact", damaged == 0, "");
    report("rogue-context-killed", rc == ECANCELED || w.status == QCEL_E_CTX_KILLED || w.status == QCEL_E_DMA, "");
    report("rogue-context-refused-further-work", rc == ECANCELED, "");
    return failures != 0;
}

/* H3: a hostile device write outside every client's mapping, repeated. */
static int escape(int reps)
{
    int rep, i;
    for (rep = 0; rep < reps; rep++) {
        int rogue, honest, rc, ok;
        struct qbuf h_in, h_out, r_in, r_out;
        qcel_submit_t r;
        qcel_wait_t w;
        qcel_stats_t before, after;
        off64_t pa;
        size_t contig;
        uint8_t *page;
        unsigned changed = 0;
        char msg[96];

        if (qcel_open("/dev/qcel/0", &rogue) || qcel_open("/dev/qcel/0", &honest)) { printf("ROGUE setup: FAIL open\n"); return 2; }
        if (qbuf_new(honest, &h_in, 4096) || qbuf_new(honest, &h_out, 4096) || qbuf_new(rogue, &r_in, 4096) || qbuf_new(rogue, &r_out, 4096)) return 2;
        page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
        if (page == MAP_FAILED || mem_offset64(page, NOFD, 4096, &pa, &contig) != 0) return 2;
        memset(page, 0xAB, 4096);
        if (qcel_stats(honest, &before)) return 2;

        snprintf(msg, sizeof msg, "(round %d)", rep + 1);
        ok = run_relu(honest, &h_in, &h_out, &i) == QCEL_E_OK && i;
        report("honest-job-before", ok, msg);
        if (qcel_test(rogue, QCEL_TEST_DMA_OOB, (uint64_t)pa)) return 2;
        relu_req(&r, &r_in, &r_out, 64);
        if (qcel_submit(rogue, &r) || wait_bounded(rogue, r.job_id, &w)) return 2;
        for (i = 0; i < 4096; i++) changed += page[i] != 0xAB;
        report("stray-write-blocked", changed == 0, msg);
        memset(&after, 0, sizeof after);
        /* the kill follows the fault report; wait for it by counting, never by time */
        for (i = 0; i < 2000; i++) {
            if (qcel_stats(honest, &after) == 0 && after.kills > before.kills) break;
            sched_yield();
            usleep(1000);
        }
        report("rogue-context-killed", after.kills == before.kills + 1, msg);
        relu_req(&r, &r_in, &r_out, 64);
        rc = qcel_submit(rogue, &r);
        report("rogue-refused-further-work", rc == ECANCELED, msg);
        ok = run_relu(honest, &h_in, &h_out, &i) == QCEL_E_OK && i;
        report("honest-job-after", ok, msg);
        ok = qcel_stats(honest, &after) == 0 && after.jobs_done >= before.jobs_done + 2;
        report("honest-counter-rises", ok, msg);
        munmap(page, 4096);
        close(rogue); close(honest);
        if (failures) return 1;
    }
    return failures != 0;
}
#endif

int main(int argc, char **argv)
{
    int rogue, victim;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2 || qcel_open("/dev/qcel/0", &rogue) || qcel_open("/dev/qcel/0", &victim)) {
        fprintf(stderr, "usage: rogue-client refusals|dma [open]|escape [N]\n");
        return 2;
    }
    if (!strcmp(argv[1], "refusals")) return refusals(rogue, victim);
#ifdef QCEL_TEST_HOOKS
    if (!strcmp(argv[1], "dma")) return dma(rogue, victim, argc > 2 && !strcmp(argv[2], "open"));
    if (!strcmp(argv[1], "escape")) return escape(argc > 2 ? atoi(argv[2]) : 20);
#endif
    fprintf(stderr, "rogue-client: unknown mode\n");
    return 2;
}
