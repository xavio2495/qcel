/*
 * S3: one process cannot take every slot of the server's shared tables.
 *   contexts: a process gets 4 open contexts, the fifth open is refused, and another process can still open one.
 *   buffers:  across its contexts a process holds at most 32 imported buffers; another process can still import.
 *   jobs:     across its contexts a process has at most 64 jobs queued or running; another process can still submit.
 *   subscriptions: two other-uid processes cannot take the last subscription slot; the controller still can.
 * The limits are the server's QCEL_PID_MAX_* and QCEL_SUBS_RESERVED. Run against a server built with -DQCEL_TEST_HOOKS (m8_modes.manifest;
 * this process is the controller). One "S3 <check>: PASS|FAIL" line each.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <unistd.h>
#include "qtest.h"

#define PID_CTX 4
#define PID_BUFS 32
#define PID_JOBS 64
#define SUBS 16

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("S3 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static int sub_one(int fd, int kind, int chid)
{
    struct sigevent ev;
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) return errno;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, _PULSE_CODE_MINAVAIL + 1, 0);
    if (MsgRegisterEvent(&ev, fd) == -1) return errno;
    return qcel_subscribe(fd, (uint32_t)kind, &ev);
}

/* Another process (another pid, another uid), run as a function so its exit status is what it found. */
static int other_open_import_submit(void)
{
    int fd;
    struct qbuf in, out;
    qcel_submit_t r;
    if (qcel_open("/dev/qcel/0", &fd)) return 1;
    if (qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096)) return 2;
    relu_req(&r, &in, &out, 64);
    if (qcel_submit(fd, &r)) return 3;
    return 0;
}

static int run_other(int (*fn)(void))
{
    int status;
    pid_t p = fork();
    if (p == 0) { if (setuid(1234) != 0) _exit(90); _exit(fn()); }
    waitpid(p, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 99;
}

/* a process that takes subscriptions on its own contexts and keeps them while it lives */
static int subscriber(int rpipe, int wpipe)
{
    int fds[PID_CTX], n = 0, got = 0, i, chid, kind;
    char c;
    if (setuid(1234) != 0) return 90;
    chid = ChannelCreate(_NTO_CHF_PRIVATE);
    for (i = 0; i < PID_CTX; i++) if (qcel_open("/dev/qcel/0", &fds[n]) == 0) n++;
    for (i = 0; i < n; i++)
        for (kind = QCEL_SUB_AT_RISK; kind <= QCEL_SUB_CONFIG; kind++)
            if (sub_one(fds[i], kind, chid) == 0) got++;
    c = (char)got;
    if (write(wpipe, &c, 1) != 1) return 91;
    (void)read(rpipe, &c, 1);   /* stay alive (holding the subscriptions) until the parent closes its end */
    return 0;
}

int main(void)
{
    int fds[PID_CTX + 4], n = 0, i, k, chid;
    struct qbuf b[PID_BUFS + 8];
    int nb = 0, jobs = 0, rc;
    char msg[160];

    setvbuf(stdout, NULL, _IOLBF, 0);
    alarm(240);   /* a hang fails this check instead of taking the whole console session with it */
    chid = ChannelCreate(_NTO_CHF_PRIVATE);
    for (i = 0; i < PID_CTX + 4; i++) if (qcel_open("/dev/qcel/0", &fds[n]) == 0) n++;
    if (n == 0) { printf("S3 setup: FAIL no context could be opened\n"); return 2; }
    snprintf(msg, sizeof msg, "%d contexts opened", n);
    report("contexts-per-process-capped", n == PID_CTX, msg);
    report("other-process-can-still-open", run_other(other_open_import_submit) == 0, "");   /* also imports and submits: the tables had room */

    for (i = 0; i < PID_BUFS + 8; i++) {
        if (qbuf_new(fds[i % n], &b[nb], 4096) == 0) nb++;
    }
    snprintf(msg, sizeof msg, "%d buffers imported", nb);
    report("buffers-per-process-capped", nb == PID_BUFS, msg);
    report("other-process-can-still-import", run_other(other_open_import_submit) == 0, "");

    /* jobs: the device is hung so they stay queued; spread over the contexts (each may hold 32, together 128) */
    if (qcel_test(fds[0], QCEL_TEST_HANG, 0)) { printf("S3 setup: FAIL the HANG hook was refused\n"); return 2; }
    for (k = 0; k < 4 * PID_JOBS && nb >= 2; k++) {
        qcel_submit_t r;
        int ctx = k % n;
        /* each context's own buffers: buffer j belongs to context j % n */
        relu_req(&r, &b[ctx], &b[ctx + n], 64);
        rc = qcel_submit(fds[ctx], &r);
        if (rc == 0) jobs++;
        else if (rc != EAGAIN) break;
    }
    snprintf(msg, sizeof msg, "%d jobs queued", jobs);
    report("jobs-per-process-capped", jobs == PID_JOBS, msg);
    report("other-process-can-still-submit", run_other(other_open_import_submit) == 0, "");

    /* subscriptions: two other-uid processes take everything they can; the controller still gets the reserved slot */
    {
        int p1[2], p2[2], q1[2], q2[2], g1 = 0, g2 = 0;
        pid_t c1, c2;
        char c;
        if (pipe(p1) || pipe(p2) || pipe(q1) || pipe(q2)) { printf("S3 setup: FAIL pipes\n"); return 2; }
        /* each child keeps only the two ends it uses: a stray copy of a write end would keep another child's read from ever seeing EOF */
        c1 = fork();
        if (c1 == 0) { close(p1[1]); close(p2[0]); close(p2[1]); close(q1[0]); close(q2[0]); close(q2[1]); _exit(subscriber(p1[0], q1[1])); }
        if (read(q1[0], &c, 1) == 1) g1 = (unsigned char)c;
        close(q1[1]);
        c2 = fork();
        if (c2 == 0) { close(p1[0]); close(p1[1]); close(q1[0]); close(p2[1]); close(q2[0]); _exit(subscriber(p2[0], q2[1])); }
        if (read(q2[0], &c, 1) == 1) g2 = (unsigned char)c;
        snprintf(msg, sizeof msg, "%d + %d subscriptions taken by two other processes (of %d slots)", g1, g2, SUBS);
        report("subscriptions-keep-a-slot-back", g1 + g2 == SUBS - 1, msg);
        rc = sub_one(fds[0], QCEL_SUB_THERMAL, chid);
        snprintf(msg, sizeof msg, "controller subscribe returned %d", rc);
        report("controller-still-subscribes", rc == 0, msg);
        close(p1[1]); close(p2[1]);
        waitpid(c1, NULL, 0); waitpid(c2, NULL, 0);
    }

    printf("S3 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
