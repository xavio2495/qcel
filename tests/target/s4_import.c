/*
 * S4: IMPORT does its slow work (map, pin, page walk) without the server lock, and a client that goes away in the middle of it leaves nothing
 * reserved behind.
 *   - A child imports 3 MiB; the test hook parks that import after the server has reserved its share and before it maps anything. While it
 *     is parked, this process completes a whole import / submit / wait / release cycle on its own context: nothing waits for the parked one.
 *   - The child is killed while parked and the hook released. The import ends without a trace: the whole 4 MiB window can be imported again.
 * Run against a server built with -DQCEL_TEST_HOOKS and a 4 MiB DMA window (m8_modes.manifest). One "S4 <check>: PASS|FAIL" line each.
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "qtest.h"

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("S4 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static void nap(void) { struct timespec ts = { 0, 2000000 }; nanosleep(&ts, NULL); }

int main(void)
{
    int fd, spins, ok, status;
    pid_t child;
    struct qbuf in, out, big;
    qcel_submit_t r;
    qcel_wait_t w;

    setvbuf(stdout, NULL, _IOLBF, 0);
    alarm(240);   /* a hang fails this check instead of taking the whole console session with it */
    if (qcel_open("/dev/qcel/0", &fd)) { printf("S4 setup: FAIL open\n"); return 2; }
    if (qcel_test(fd, QCEL_TEST_IMPORT_HOLD, 3u << 20)) { printf("S4 setup: FAIL the IMPORT_HOLD hook was refused\n"); return 2; }

    child = fork();
    if (child == 0) {
        int cfd;
        struct qbuf b;
        if (!freopen("/dev/null", "w", stdout)) _exit(5);   /* never holds the check's pipe open */
        if (qcel_open("/dev/qcel/0", &cfd)) _exit(3);
        _exit(qbuf_new(cfd, &b, 3u << 20) == 0 ? 0 : 4);   /* blocks in the server while the hook holds it */
    }
    for (spins = 0; spins < 300 && qcel_test(fd, QCEL_TEST_IMPORT_HOLD, UINT64_MAX) != 0; spins++) { struct timespec ts = { 0, 100000000 }; nanosleep(&ts, NULL); }
    spins = qcel_test(fd, QCEL_TEST_IMPORT_HOLD, UINT64_MAX);
    ok = spins == 0;
    if (!ok) { int st = -1; pid_t w2 = waitpid(child, &st, WNOHANG); printf("S4 info: query returned %d, child %s, status %d\n", spins, w2 == child ? "exited" : "still running", st); }
    report("import-is-parked", ok, "the child's IMPORT is waiting inside the server");
    if (!ok) return 2;   /* the next step would park on whatever import arrives */

    /* the server's lock is free: a whole cycle on another context goes through */
    ok = qbuf_new(fd, &in, 4096) == 0 && qbuf_new(fd, &out, 4096) == 0;
    if (ok) {
        relu_req(&r, &in, &out, 64);
        ok = qcel_submit(fd, &r) == 0 && wait_bounded(fd, r.job_id, &w) == 0 && w.status == QCEL_E_OK;
    }
    report("others-run-while-an-import-is-in-progress", ok, ok ? "import, submit, wait finished during the parked import" : "the cycle did not finish");
    if (ok) { (void)qcel_release(fd, in.id); (void)qcel_release(fd, out.id); }

    /* the importer dies in the middle of it */
    kill(child, SIGKILL);
    waitpid(child, &status, 0);
    (void)qcel_test(fd, QCEL_TEST_IMPORT_HOLD, 0);
    big.size = 4u << 20;   /* made once; only the IMPORT is retried, so a failed try holds no new memory */
    big.shm = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    ok = big.shm >= 0 && ftruncate(big.shm, (off_t)big.size) == 0;
    for (spins = 0, ok = ok ? 0 : -1; spins < 5000 && ok == 0; spins++) {   /* the parked import ends on its own thread: bounded wait, not a timing claim */
        if (qcel_import(fd, big.shm, big.size, &big.id) == 0) ok = 1;
        else nap();
    }
    ok = ok == 1;
    report("a-vanished-importer-leaves-nothing-reserved", ok, ok ? "the whole 4 MiB window is importable again" : "the window stayed reserved");

    /* the framework's own unlock of the attribute lock after each handler never failed, over every call above */
    report("attribute-lock-stays-balanced", qcel_test(fd, QCEL_TEST_ATTR_UNLOCK_CHECK, 0) == 0, "no framework unlock failed");

    printf("S4 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
