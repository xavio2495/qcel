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
 *   stress N  (test hooks only) 3 variants x N rounds with several jobs outstanding for the rogue and the honest
 *             clients at once, interleaved: an honest client is never killed and none of its jobs fail.
 *   fakefault (test hooks only) an IOMMU fault that no job caused: nobody may be killed.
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


/* Outstanding jobs, interleaved: submit all of a round's jobs first, then wait for each. */
struct client { int fd; struct qbuf in, out; unsigned n; qcel_submit_t req[4]; };

static int stress_round(int variant, unsigned round, unsigned *rogue_killed)
{
    struct client rogue, h[2];
    unsigned nh = variant == 2 ? 2 : 1, i, k, hn[2], rn;
    unsigned order[16], no = 0, bad = 0;
    qcel_stats_t before, after;
    off64_t pa;
    size_t contig;
    uint8_t *page;
    qcel_wait_t w;
    char msg[64];

    snprintf(msg, sizeof msg, "(variant %c round %u)", 'A' + variant, round + 1);
    if (qcel_open("/dev/qcel/0", &rogue.fd)) return 2;
    if (qbuf_new(rogue.fd, &rogue.in, 4096) || qbuf_new(rogue.fd, &rogue.out, 4096)) return 2;
    for (i = 0; i < nh; i++) {
        if (qcel_open("/dev/qcel/0", &h[i].fd)) return 2;
        if (qbuf_new(h[i].fd, &h[i].in, 4096) || qbuf_new(h[i].fd, &h[i].out, 4096)) return 2;
    }
    page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    if (page == MAP_FAILED || mem_offset64(page, NOFD, 4096, &pa, &contig) != 0) return 2;
    memset(page, 0xAB, 4096);
    for (i = 0; i < 64; i++) { rogue.in.mem[i] = (int8_t)(i - 20); for (k = 0; k < nh; k++) h[k].in.mem[i] = (int8_t)(i * 3 - 90); }
    if (qcel_stats(h[0].fd, &before)) return 2;

    rn = variant == 1 ? 3 : variant == 2 ? 2 : 1;                  /* rogue jobs outstanding */
    hn[0] = variant == 0 ? 4 : 3; hn[1] = 3;                       /* honest jobs outstanding, per client */
    /* the order: honest and rogue submissions interleaved, with the rogue's first job in the middle */
    for (i = 0; i < hn[0] / 2; i++) order[no++] = 1;               /* honest client 1 */
    order[no++] = 0;                                              /* rogue's first (the faulty) */
    for (i = 0; i < nh - 1 && variant == 2; i++) order[no++] = 2;  /* honest client 2 */
    for (i = hn[0] / 2; i < hn[0]; i++) order[no++] = 1;
    for (i = 1; i < rn; i++) order[no++] = 0;
    if (variant == 2) for (i = 1; i < hn[1]; i++) order[no++] = 2;
    if (qcel_test(rogue.fd, QCEL_TEST_DMA_OOB, (uint64_t)pa)) return 2;   /* arms the rogue's next job */
    {
        unsigned sub_r = 0, sub_h[2] = { 0, 0 };
        for (i = 0; i < no; i++) {
            struct client *c = order[i] == 0 ? &rogue : order[i] == 1 ? &h[0] : &h[1];
            unsigned *cnt = order[i] == 0 ? &sub_r : order[i] == 1 ? &sub_h[0] : &sub_h[1];
            relu_req(&c->req[*cnt], &c->in, &c->out, 64);
            if (qcel_submit(c->fd, &c->req[*cnt])) { if (order[i] == 0) { (*cnt)++; continue; } return 2; }
            (*cnt)++;
        }
        rogue.n = sub_r; h[0].n = sub_h[0]; h[1].n = sub_h[1];
    }
    /* every honest job must complete, and complete OK */
    for (k = 0; k < nh; k++)
        for (i = 0; i < h[k].n; i++) {
            if (wait_bounded(h[k].fd, h[k].req[i].job_id, &w)) { bad++; continue; }
            if (w.status != QCEL_E_OK) bad++;
        }
    for (i = 0; i < rogue.n; i++) (void)wait_bounded(rogue.fd, rogue.req[i].job_id, &w);   /* whatever happened to the rogue */
    for (i = 0; i < 4096; i++) if (page[i] != 0xAB) bad++;                                /* the stray write was blocked */
    report("honest-jobs-all-ok", bad == 0, msg);
    /* the honest clients can still work: they were not killed */
    for (k = 0; k < nh; k++) {
        int ok;
        report("honest-client-alive", run_relu(h[k].fd, &h[k].in, &h[k].out, &ok) == QCEL_E_OK && ok, msg);
    }
    for (i = 0; i < 300; i++) {                                  /* the kill, if any, follows the fault report */
        if (qcel_stats(h[0].fd, &after) == 0 && after.kills > before.kills) break;
        usleep(1000);
    }
    memset(&after, 0, sizeof after);
    (void)qcel_stats(h[0].fd, &after);
    report("at-most-the-rogue-killed", after.kills <= before.kills + 1, msg);
    if (after.kills > before.kills) (*rogue_killed)++;
    munmap(page, 4096);
    close(rogue.fd);
    for (i = 0; i < nh; i++) close(h[i].fd);
    return failures ? 1 : 0;
}

static int stress(int rounds)
{
    unsigned v, r, killed[3] = { 0, 0, 0 };
    for (v = 0; v < 3; v++)
        for (r = 0; r < (unsigned)rounds; r++) {
            int rc = stress_round((int)v, r, &killed[v]);
            if (rc) return rc;
        }
    printf("ROGUE info: rogue killed in %u/%u/%u of %d rounds (variants A/B/C); no honest client was killed\n", killed[0], killed[1], killed[2], rounds);
    return failures != 0;
}

/* An IOMMU fault with no E_DMA completion behind it blames nobody. */
static int fakefault(void)
{
    int fd, i, ok;
    struct qbuf in, out;
    qcel_stats_t before, after;

    if (qcel_open("/dev/qcel/0", &fd) || qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096) || qcel_stats(fd, &before)) return 2;
    if (qcel_test(fd, QCEL_TEST_FAKE_FAULT, 0x1234000ull)) return 2;
    for (i = 0; i < 40; i++) {                               /* plenty of completions: the fault outlives its window */
        ok = 0;
        if (run_relu(fd, &in, &out, &ok) != QCEL_E_OK || !ok) { report("jobs-complete-after-fault", 0, ""); return 1; }
    }
    usleep(400000);                                          /* and its age as well */
    if (qcel_stats(fd, &after)) return 2;
    report("nobody-killed", after.kills == before.kills, "");
    report("client-still-works", run_relu(fd, &in, &out, &ok) == QCEL_E_OK && ok, "");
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
#ifdef QCEL_TEST_HOOKS
    /* these open their own contexts; holding two more here would count against the per-process limit */
    if (argc > 1 && !strcmp(argv[1], "escape")) return escape(argc > 2 ? atoi(argv[2]) : 20);
    if (argc > 1 && !strcmp(argv[1], "stress")) return stress(argc > 2 ? atoi(argv[2]) : 50);
#endif
    if (argc < 2 || qcel_open("/dev/qcel/0", &rogue) || qcel_open("/dev/qcel/0", &victim)) {
        fprintf(stderr, "usage: rogue-client refusals|dma [open]|escape [N]|stress [N]|fakefault\n");
        return 2;
    }
    if (!strcmp(argv[1], "refusals")) return refusals(rogue, victim);
#ifdef QCEL_TEST_HOOKS
    if (!strcmp(argv[1], "dma")) return dma(rogue, victim, argc > 2 && !strcmp(argv[2], "open"));
    if (!strcmp(argv[1], "fakefault")) return fakefault();
#endif
    fprintf(stderr, "rogue-client: unknown mode\n");
    return 2;
}
