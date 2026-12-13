/*
 * Does a client without a contract, at a higher thread priority, delay a contract holder past the blocking term that admission
 * counted on? Asserts on counts only, in device cycles and completion order; nothing here reads a clock.
 *
 * The device runs one job at a time (queue depth 1, jobs of about 262,000 cycles, cap 300,000), so the blocking term B is
 * about one job. Each round, client B (no contract) queues eight GEMM jobs, then client A (contract holder) submits one
 * small job. A job of A that waits for more than B cycles from accept to completion has waited behind more than one job:
 * the guarantee admission gave it did not hold. Phase 1: B above A. Phase 2 (control): A above B.
 * Required: with B above A, no round over the blocking term, and A's wait never longer than the rest of the one B job already on
 * the device plus A's own run (so no queued B job got ahead of it); the control (A above B) also never over the term. How many
 * B jobs complete before A is reported but not asserted: it depends on how many had already finished when A was submitted.
 *   m8_starve            prints "STARVE ..." lines; exit 0 only if every check holds
 */
#include <pthread.h>
#include <sched.h>
#include "qtest.h"

#define ROUNDS 20
#define B_JOBS 8

static int setprio(int prio)
{
    return pthread_setschedprio(pthread_self(), prio);
}

static int phase(const char *tag, unsigned *worst, int fd_a, int fd_b, int prio_a, int prio_b, uint64_t bound, struct qbuf *a_in, struct qbuf *a_out,
                 struct qbuf *gi, struct qbuf *gw, struct qbuf *go)
{
    unsigned r, over = 0, ahead_total = 0, worst_ahead = 0, queued_behind = 0;
    uint64_t worst_wait = 0;

    for (r = 0; r < ROUNDS; r++) {
        qcel_submit_t bj[B_JOBS], aj;
        qcel_wait_t w, wa;
        unsigned i, ahead = 0;
        uint64_t first_b_seq = 0, a_seq, bmax = 0;

        if (setprio(prio_b)) { printf("STARVE setup: FAIL setprio\n"); return -1; }
        for (i = 0; i < B_JOBS; i++) {
            memset(&bj[i], 0, sizeof bj[i]);
            bj[i].op = QCEL_OP_GEMM_INT8;
            bj[i].in.buf_id = gi->id; bj[i].in.len = 65536; bj[i].wt.buf_id = gw->id; bj[i].wt.len = 65536; bj[i].out.buf_id = go->id; bj[i].out.len = 65536;
            bj[i].dims[0] = bj[i].dims[1] = bj[i].dims[2] = 256;
            if (qcel_submit(fd_b, &bj[i])) { printf("STARVE setup: FAIL submit B\n"); return -1; }
        }
        if (setprio(prio_a)) { printf("STARVE setup: FAIL setprio\n"); return -1; }
        relu_req(&aj, a_in, a_out, 64);
        if (qcel_submit(fd_a, &aj) || wait_bounded(fd_a, aj.job_id, &wa)) { printf("STARVE setup: FAIL A\n"); return -1; }
        a_seq = wa.done_seq;
        for (i = 0; i < B_JOBS; i++) {
            if (wait_bounded(fd_b, bj[i].job_id, &w)) { printf("STARVE setup: FAIL wait B\n"); return -1; }
            if (!first_b_seq || w.done_seq < first_b_seq) first_b_seq = w.done_seq;
            if (w.done_seq < a_seq) ahead++;
            if (w.cycles > bmax) bmax = w.cycles;
        }
        if (wa.wait_cycles > bound) over++;
        if (wa.wait_cycles > bmax + wa.cycles) queued_behind++;   /* waited for more than the job already on the device */
        if (wa.wait_cycles > worst_wait) worst_wait = wa.wait_cycles;
        ahead_total += ahead;
        if (ahead > worst_ahead) worst_ahead = ahead;
    }
    *worst = queued_behind;
    printf("STARVE %s: %u rounds, holder's job waited longer than the blocking term (%llu cycles) in %u; B jobs completed ahead of it: %u in all, at most %u of %d in one round (not asserted); rounds where it waited for more than one B job: %u; longest wait %llu cycles\n",
           tag, ROUNDS, (unsigned long long)bound, over, ahead_total, worst_ahead, B_JOBS, queued_behind, (unsigned long long)worst_wait);
    return (int)over;
}

int main(void)
{
    int fd_a, fd_b, over1, over2, ok;
    unsigned worst1 = 0, worst2 = 0;
    qcel_config_t cur, now;
    qcel_cfg cfg;
    qcel_contract_t c;
    qcel_caps_t caps;
    struct qbuf a_in, a_out, gi, gw, go;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd_a) || qcel_open("/dev/qcel/0", &fd_b) || qcel_config_get(fd_a, &cur)) { printf("STARVE setup: FAIL open\n"); return 2; }
    if (qbuf_new(fd_a, &a_in, 4096) || qbuf_new(fd_a, &a_out, 4096) || qbuf_new(fd_b, &gi, 65536) || qbuf_new(fd_b, &gw, 65536) || qbuf_new(fd_b, &go, 65536)) {
        printf("STARVE setup: FAIL buffers\n"); return 2;
    }
    cfg = cur.cfg; cfg.queue_depth = 1; cfg.max_job_cycles = 300000; cfg.batch_window_ns = 0; cfg.clk_div = 1;
    if (qcel_config_set(fd_a, &cfg, &now) || qcel_caps(fd_a, &caps)) { printf("STARVE setup: FAIL config\n"); return 2; }
    if (setprio(10)) { printf("STARVE setup: FAIL setprio\n"); return 2; }
    memset(&c, 0, sizeof c); strcpy(c.name, "holder"); c.period_ns = c.deadline_ns = 50000000ull; c.wcet_cycles = 2000;
    if (qcel_contract(fd_a, &c) || c.result != 0) { printf("STARVE setup: FAIL contract (%s)\n", c.why); return 2; }
    printf("STARVE setup: blocking term %llu cycles, contract holder at priority 10 and client without a contract at 50\n", (unsigned long long)now.blocking_cycles);
    over1 = phase("B above A", &worst1, fd_a, fd_b, 10, 50, now.blocking_cycles, &a_in, &a_out, &gi, &gw, &go);
    over2 = phase("A above B (control)", &worst2, fd_a, fd_b, 50, 10, now.blocking_cycles, &a_in, &a_out, &gi, &gw, &go);
    c.flags = 1; (void)qcel_contract(fd_a, &c);
    (void)qcel_config_set(fd_a, &cur.cfg, &now);
    ok = over1 == 0 && over2 == 0 && worst1 == 0;
    printf("STARVE no-contract-client-never-delays-the-holder-past-the-blocking-term: %s\n", over1 == 0 ? "PASS" : "FAIL");
    printf("STARVE holder-waits-for-at-most-the-one-job-on-the-device: %s\n", worst1 == 0 ? "PASS" : "FAIL");
    printf("STARVE control-holder-above-the-flood-unchanged: %s\n", over2 == 0 ? "PASS" : "FAIL");
    (void)worst2;
    printf("STARVE result: %s\n", ok ? "PASS" : "FAIL");
    return !ok;
}
