/*
 * prio-client <priority> <jobs> [outstanding]: runs RELU jobs at the given priority and prints counts only:
 * how many finished, how many earlier-submitted jobs they overtook in the queue, and the largest
 * queueing delay beyond a job's own run, in device cycles, next to the published blocking term.
 */
#include <inttypes.h>
#include <pthread.h>
#include "../tests/target/qtest.h"

int main(int argc, char **argv)
{
    int prio, fd, rc;
    unsigned jobs, outstanding = 4, i, sent = 0, done = 0, over = 0, errs = 0;
    uint64_t jumps = 0, max_extra = 0, ids[16], first_seq = 0, last_seq = 0;
    struct qbuf in, out;
    qcel_caps_t caps;

    if (argc < 3) { fprintf(stderr, "usage: prio-client <priority> <jobs> [outstanding<=16]\n"); return 2; }
    prio = atoi(argv[1]); jobs = (unsigned)atoi(argv[2]);
    if (argc > 3) outstanding = (unsigned)atoi(argv[3]);
    if (jobs == 0 || outstanding == 0 || outstanding > 16 || pthread_setschedprio(pthread_self(), prio) != 0) return 2;
    if (qcel_open("/dev/qcel/0", &fd) || qcel_caps(fd, &caps) || qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096)) return 1;
    for (i = 0; i < 64 * 16; i++) in.mem[i] = (int8_t)(i * 5);

    while (done < jobs) {
        while (sent < jobs && sent - done < outstanding) {
            qcel_submit_t r;
            relu_req(&r, &in, &out, 64);
            r.in.off = r.out.off = (uint64_t)(sent % 16) * 64;
            if ((rc = qcel_submit(fd, &r))) { printf("prio-client: submit rc %d\n", rc); return 1; }
            ids[sent % 16] = r.job_id;
            sent++;
        }
        {
            qcel_wait_t w;
            if (wait_bounded(fd, ids[done % 16], &w)) { printf("prio-client: wait failed\n"); return 1; }
            if (w.status != QCEL_E_OK) errs++;
            jumps += w.queue_jumps;
            if (!first_seq) first_seq = w.done_seq;
            last_seq = w.done_seq;
            if (w.wait_cycles > caps.blocking_cycles + w.cycles) over++;
            if (w.wait_cycles > w.cycles && w.wait_cycles - w.cycles > max_extra) max_extra = w.wait_cycles - w.cycles;
            done++;
        }
    }
    printf("prio-client priority %d: jobs %u errors %u overtook %" PRIu64 " earlier jobs, completion positions %" PRIu64 "..%" PRIu64
           ", worst queueing delay beyond own run %" PRIu64 " device cycles (bound %" PRIu64 "), over bound %u\n",
           prio, done, errs, jumps, first_seq, last_seq, max_extra, caps.blocking_cycles, over);
    return errs || over;
}
