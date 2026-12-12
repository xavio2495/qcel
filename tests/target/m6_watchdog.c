/*
 * H1 and H2: a hung device and a garbage completion record each end in a reset, in-flight jobs fail with
 * QCEL_E_RESET, contexts and buffers survive, and the next job succeeds. Needs test hooks and fault-inject=on.
 * Waits are bounded only to detect a hang; no check depends on elapsed time.
 */
#include "qtest.h"

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("H %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

int main(void)
{
    int fd, fd2, st, ok, i;
    struct qbuf in, out, in2, out2;
    qcel_stats_t before, after;
    qcel_submit_t r[4];
    qcel_wait_t w[4];
    unsigned resets = 0, oks = 0, wrong = 0;
    char msg[96];

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd) || qcel_open("/dev/qcel/0", &fd2) ||
        qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096) || qbuf_new(fd2, &in2, 4096) || qbuf_new(fd2, &out2, 4096)) {
        printf("H setup: FAIL\n");
        return 2;
    }
    qcel_stats(fd, &before);

    /* H1: the device hangs on the next job */
    if (qcel_test(fd, QCEL_TEST_HANG, 0)) { printf("H setup: HANG hook refused\n"); return 2; }
    st = run_relu(fd, &in, &out, NULL);
    snprintf(msg, sizeof msg, "status %d", st);
    report("hang-job-fails-with-reset", st == QCEL_E_RESET, msg);
    st = run_relu(fd, &in, &out, &ok);
    report("next-job-succeeds-after-reset", st == QCEL_E_OK && ok, "");
    st = run_relu(fd2, &in2, &out2, &ok);
    report("other-context-survives-with-its-buffers", st == QCEL_E_OK && ok, "");
    qcel_stats(fd, &after);
    snprintf(msg, sizeof msg, "resets %llu -> %llu", (unsigned long long)before.resets, (unsigned long long)after.resets);
    report("reset-counted", after.resets > before.resets && after.faults > before.faults && after.contexts == 2, msg);

    /* H2: a garbage completion record: nothing is marked done wrongly, the device is reset */
    qcel_stats(fd, &before);
    if (qcel_test(fd, QCEL_TEST_BAD_CQE, 0)) { printf("H setup: BAD_CQE hook refused\n"); return 2; }
    for (i = 0; i < 4; i++) {
        relu_req(&r[i], &in, &out, 64);
        r[i].in.off = (uint64_t)i * 64; r[i].out.off = (uint64_t)i * 64;
        memset(in.mem + i * 64, 0x7f, 64); /* positive: output must equal input */
        memset(out.mem + i * 64, 0x55, 64);
        if (qcel_submit(fd, &r[i])) { printf("H setup: submit failed\n"); return 2; }
    }
    for (i = 0; i < 4; i++) {
        if (wait_bounded(fd, r[i].job_id, &w[i])) { printf("H setup: wait failed\n"); return 2; }
        if (w[i].status == QCEL_E_RESET) resets++;
        else if (w[i].status == QCEL_E_OK) { oks++; wrong += memcmp(in.mem + i * 64, out.mem + i * 64, 64) != 0; }
        else wrong++;
    }
    snprintf(msg, sizeof msg, "%u reset, %u ok", resets, oks);
    report("bad-completion-fails-in-flight-jobs", resets >= 1, msg);
    report("no-job-wrongly-marked-done", wrong == 0, "");
    qcel_stats(fd, &after);
    report("bad-completion-reset-counted", after.resets > before.resets, "");
    st = run_relu(fd, &in, &out, &ok);
    report("next-job-succeeds-after-bad-completion", st == QCEL_E_OK && ok, "");

    printf("H result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
