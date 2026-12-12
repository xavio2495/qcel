/*
 * H4: the driver is killed and its supervisor (slm) starts it again. Two client processes each have jobs
 * queued at the moment of the kill. Every one of those jobs is lost (count asserted: lost == submitted but
 * not yet reaped), both clients reopen with qcel_reopen(), re-import their buffers and carry on, and the new
 * driver is a different process.
 */
#include "qtest.h"
#include <signal.h>
#include <sys/wait.h>

#define PENDING 6
#define AFTER 200

static int failures;

static void report(const char *who, const char *name, int ok, const char *detail)
{
    printf("H4 %s %s: %s%s%s\n", who, name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

/* Runs one client's side. `ready` is written once its jobs are queued, `go` is read before it looks at them. */
static int client(const char *who, int ready_fd, int go_fd)
{
    int fd, rc, i, lost = 0, st, ok;
    struct qbuf a, b, c, in, out;
    qcel_submit_t r;
    qcel_wait_t w;
    uint64_t ids[PENDING];
    qcel_version_t v0, v1;
    char msg[96], tok = 'R';

    fd = -1;
    if (qcel_reopen(&fd, "/dev/qcel/0") || qcel_version(fd, &v0) || qbuf_new(fd, &a, 65536) || qbuf_new(fd, &b, 65536) ||
        qbuf_new(fd, &c, 65536) || qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096)) { printf("H4 %s setup: FAIL\n", who); return 1; }
    st = run_relu(fd, &in, &out, &ok);
    report(who, "job-before-kill", st == QCEL_E_OK && ok, "");
    for (i = 0; i < PENDING; i++) {
        memset(&r, 0, sizeof r);
        r.op = QCEL_OP_GEMM_INT8;
        r.in.buf_id = a.id; r.in.len = 65536; r.wt.buf_id = b.id; r.wt.len = 65536; r.out.buf_id = c.id; r.out.len = 65536;
        r.dims[0] = r.dims[1] = r.dims[2] = 256;
        if (qcel_submit(fd, &r)) { printf("H4 %s setup: submit failed\n", who); return 1; }
        ids[i] = r.job_id;
    }
    if (write(ready_fd, &tok, 1) != 1 || read(go_fd, &tok, 1) != 1) return 1; /* the driver is killed in between */

    for (i = 0; i < PENDING; i++) {
        rc = wait_bounded(fd, ids[i], &w);
        if (rc != 0) lost++;
    }
    snprintf(msg, sizeof msg, "%d of %d jobs submitted and not reaped were lost", lost, PENDING);
    report(who, "in-flight-jobs-lost-exactly", lost == PENDING, msg);

    rc = qcel_reopen(&fd, "/dev/qcel/0");
    report(who, "reopen", rc == 0, "");
    if (rc) return 1;
    rc = qcel_version(fd, &v1);
    report(who, "new-driver-process", rc == 0 && v1.server_pid != v0.server_pid, "");
    rc = qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096);
    for (i = 0, ok = 1; !rc && i < AFTER; i++) {
        int good;
        st = run_relu(fd, &in, &out, &good);
        ok &= st == QCEL_E_OK && good;
    }
    report(who, "continues-after-restart", !rc && ok, "re-imported and ran jobs");
    return failures != 0;
}

int main(void)
{
    int up[2], down[2], status = 0;
    pid_t kid;
    char tok;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (pipe(up) || pipe(down)) return 2;
    kid = fork();
    if (kid == 0) { _exit(client("client-B", up[1], down[0])); }
    {
        int pup[2], pdown[2];
        if (pipe(pup) || pipe(pdown)) return 2;
        /* the parent is client A; it signals itself through its own pair of pipes */
        {
            pid_t me = fork(); /* run A in a grandchild-free way: A is a second child so main only coordinates */
            if (me == 0) _exit(client("client-A", pup[1], pdown[0]));
            if (read(up[0], &tok, 1) != 1 || read(pup[0], &tok, 1) != 1) { printf("H4 setup: FAIL clients not ready\n"); return 2; }
            printf("H4 killing the driver with jobs queued in both clients\n");
            {   int pfd;
                qcel_version_t v;
                if (qcel_open("/dev/qcel/0", &pfd) || qcel_version(pfd, &v) || kill((pid_t)v.server_pid, SIGKILL) != 0) {
                    printf("H4 setup: FAIL could not kill the driver\n");
                    return 2;
                }
                close(pfd);
            }
            if (write(down[1], "G", 1) != 1 || write(pdown[1], "G", 1) != 1) return 2;
            if (waitpid(me, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) failures++;
        }
    }
    if (waitpid(kid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) failures++;
    printf("H4 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
