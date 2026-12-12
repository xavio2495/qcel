/*
 * An interrupt storm from the device is bounded and counted, and the server stays responsive throughout:
 * jobs keep completing correctly while it lasts. Needs test hooks and fault-inject=on.
 */
#include "qtest.h"

#define STORM_BOUND 256u /* the device model's hard limit on injected interrupts */
#define JOBS 300

int main(void)
{
    int fd, i, good, ok = 1;
    unsigned jobs_run = 0;
    struct qbuf in, out;
    qcel_stats_t before, after;
    qcel_version_t v;
    char msg[120];

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd) || qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096) ||
        qcel_stats(fd, &before) || qcel_test(fd, QCEL_TEST_IRQ_STORM, 0)) { printf("STORM setup: FAIL\n"); return 2; }
    for (i = 0; i < JOBS; i++) {
        if (run_relu(fd, &in, &out, &good) != QCEL_E_OK || !good) ok = 0;
        jobs_run++;
        if (i % 50 == 0 && qcel_version(fd, &v)) ok = 0; /* still answering control requests mid-storm */
    }
    qcel_stats(fd, &after);
    snprintf(msg, sizeof msg, "%u spurious interrupts counted over %u jobs", after.irqs_spurious - before.irqs_spurious, jobs_run);
    /* every job can account for at most one interrupt that found nothing (coalesced completions), so the storm's
       own contribution is what exceeds that, and it can never exceed the device's bound */
    printf("STORM jobs-correct-and-server-responsive: %s\n", ok ? "PASS" : "FAIL");
    printf("STORM counted: %s %s\n", after.irqs_spurious > before.irqs_spurious ? "PASS" : "FAIL", msg);
    printf("STORM bounded: %s\n", after.irqs_spurious - before.irqs_spurious <= STORM_BOUND + jobs_run ? "PASS" : "FAIL");
    printf("STORM no-device-fault: %s\n", after.faults == before.faults ? "PASS" : "FAIL");
    return !(ok && after.irqs_spurious > before.irqs_spurious && after.irqs_spurious - before.irqs_spurious <= STORM_BOUND + jobs_run &&
             after.faults == before.faults);
}
