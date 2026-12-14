/*
 * S2: a thread blocked in WAIT is always answered.
 *   cancel:  thread A waits on a queued job; thread B cancels it; A must return ECANCELED (not stay blocked).
 *   timeout: a timed-out WAIT clears the server's record of the waiter: the same job can be waited on again at once (EBUSY would mean the
 *            server still holds the dead waiter), and the second wait times out the same way.
 * The device is hung by QCEL_TEST_HANG so the job under test stays queued until the watchdog resets it; a round in which that did not hold
 * (the reset came first) is retried. Nothing here depends on elapsed time except that a bound turns a hang into a failure.
 * One "S2 <check>: PASS|FAIL" line each.
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <time.h>
#include <unistd.h>
#include "../../lib/libqcel.c"

#define NJOBS 24
#define ROUNDS 50

static int failures;
static int fd;
static uint32_t bi, bw, bo;

static void report(const char *name, int ok, const char *detail)
{
    printf("S2 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static int shared(uint64_t size)
{
    int s = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (s < 0 || ftruncate(s, (off_t)size) != 0) return -1;
    return s;
}

static void nap(void)
{
    struct timespec ts = { 0, 2000000 };
    nanosleep(&ts, NULL);
}

/* The thread is blocked waiting for a reply (STATE_REPLY), read from procfs. */
static int in_reply_state(int procfd, int tid)
{
    procfs_status st;
    memset(&st, 0, sizeof st);
    st.tid = (unsigned)tid;
    if (devctl(procfd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL) != EOK) return 0;
    return st.state == STATE_REPLY;
}

struct waiter { uint64_t job; int tid, rc; volatile int started, done; uint64_t timeout_ns; };

static void *waiter_main(void *arg)
{
    struct waiter *w = arg;
    qcel_wait_t out;
    w->tid = gettid();
    w->started = 1;
    if (w->timeout_ns) { uint64_t ns = w->timeout_ns; TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_REPLY, NULL, &ns, NULL); }
    w->rc = qcel_wait(fd, w->job, &out);
    w->done = 1;
    return NULL;
}

/* Hangs the device, floods big jobs, and returns the id of the last one if it is still queued. Fills ids[]. */
static int flood(uint64_t *ids, int *n, uint64_t *target)
{
    qcel_submit_t r;
    uint32_t st = 0;
    int i;
    if (qcel_test(fd, QCEL_TEST_HANG, 0)) { printf("S2 setup: FAIL the HANG hook was refused\n"); exit(2); }
    for (i = 0; i < NJOBS; i++) {
        memset(&r, 0, sizeof r);
        r.op = QCEL_OP_GEMM_INT8;
        r.in.buf_id = bi; r.in.len = 65536;
        r.wt.buf_id = bw; r.wt.len = 65536;
        r.out.buf_id = bo; r.out.len = 65536;
        r.dims[0] = r.dims[1] = r.dims[2] = 256;
        if (qcel_submit(fd, &r)) { printf("S2 setup: FAIL submit at %d\n", i); exit(2); }
        ids[i] = r.job_id;
    }
    *n = NJOBS;
    *target = ids[NJOBS - 1];
    return qcel_poll(fd, *target, &st) == 0 && st == QCEL_JOB_QUEUED;
}

static void reap(const uint64_t *ids, int n)
{
    int i;
    for (i = 0; i < n; i++) { qcel_wait_t w; (void)qcel_wait(fd, ids[i], &w); }
}

/* Starts the waiter and returns once its thread is blocked in the server (or fails after a bound). */
static int start_waiter(pthread_t *th, struct waiter *w, uint64_t job, uint64_t timeout_ns, int procfd)
{
    int spins;
    memset(w, 0, sizeof *w);
    w->job = job; w->timeout_ns = timeout_ns;
    if (pthread_create(th, NULL, waiter_main, w)) return -1;
    for (spins = 0; spins < 5000 && !w->started; spins++) nap();
    for (spins = 0; spins < 5000 && !w->done && !in_reply_state(procfd, w->tid); spins++) nap();
    return 0;
}

int main(void)
{
    uint64_t ids[NJOBS], target;
    int n, round, cancelled_ok = 0, timeout_ok = 0, bad = 0, procfd;
    char msg[160];

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd)) { printf("S2 setup: FAIL open\n"); return 2; }
    if (qcel_import(fd, shared(65536), 65536, &bi) || qcel_import(fd, shared(65536), 65536, &bw) || qcel_import(fd, shared(65536), 65536, &bo)) {
        printf("S2 setup: FAIL import\n");
        return 2;
    }
    procfd = open("/proc/self/as", O_RDONLY);
    if (procfd < 0) { printf("S2 setup: FAIL /proc/self/as\n"); return 2; }

    /* cancel: the blocked waiter gets ECANCELED */
    for (round = 0; round < ROUNDS && !cancelled_ok && !bad; round++) {
        pthread_t th;
        struct waiter w;
        int spins;
        if (!flood(ids, &n, &target)) { reap(ids, n); continue; }
        if (start_waiter(&th, &w, target, 0, procfd)) { printf("S2 setup: FAIL thread\n"); return 2; }
        if (w.done) { reap(ids, n); pthread_join(th, NULL); continue; }
        if (qcel_cancel(fd, target) != 0) { for (spins = 0; spins < 5000 && !w.done; spins++) nap(); reap(ids, n); if (!w.done) bad = 1; continue; }
        for (spins = 0; spins < 5000 && !w.done; spins++) nap();   /* bounded: only turns a hang into a failure */
        if (!w.done) { report("cancel-answers-the-waiter", 0, "the waiter is still blocked after the cancel"); return 1; }
        pthread_join(th, NULL);
        snprintf(msg, sizeof msg, "waiter returned %d", w.rc);
        if (w.rc == ECANCELED) cancelled_ok = 1; else { bad = 1; report("cancel-answers-the-waiter", 0, msg); }
        reap(ids, n);
    }
    if (!bad) report("cancel-answers-the-waiter", cancelled_ok, cancelled_ok ? "the blocked WAIT returned ECANCELED" : "no round kept the job queued");

    /* timeout: the dead waiter is forgotten */
    bad = 0;
    for (round = 0; round < ROUNDS && !timeout_ok && !bad; round++) {
        pthread_t th;
        struct waiter w;
        int spins, again;
        qcel_wait_t out;
        uint64_t ns = 300000000ull;
        if (!flood(ids, &n, &target)) { reap(ids, n); continue; }
        if (start_waiter(&th, &w, target, ns, procfd)) { printf("S2 setup: FAIL thread\n"); return 2; }
        for (spins = 0; spins < 5000 && !w.done; spins++) nap();
        if (!w.done) { report("timeout-unblocks-the-waiter", 0, "the timed WAIT never returned"); return 1; }
        pthread_join(th, NULL);
        if (w.rc == 0 || qcel_poll(fd, target, &(uint32_t){ 0 }) != 0) { reap(ids, n); continue; }   /* the job finished before the timeout: retry */
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
        again = qcel_wait(fd, target, &out);
        snprintf(msg, sizeof msg, "first wait %d, second wait %d", w.rc, again);
        if (again == EBUSY) { report("timeout-clears-the-waiter", 0, msg); bad = 1; }
        else if (again == 0 || again == ENOENT) { reap(ids, n); continue; }
        else { timeout_ok = 1; report("timeout-clears-the-waiter", 1, msg); }
        if (qcel_cancel(fd, target) != 0) { /* already on the device by now: it is reaped below */ }
        reap(ids, n);
    }
    if (!bad && !timeout_ok) report("timeout-clears-the-waiter", 0, "no round kept the job queued");

    close(procfd);
    printf("S2 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
