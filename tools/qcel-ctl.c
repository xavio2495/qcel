/* qcel-ctl: show what a running driver reports, counts only.
   Usage: qcel-ctl [version|caps|stats] [device]
   Built with -DQCEL_TEST_HOOKS it can also arm one device fault: qcel-ctl fault hang|badcqe|dmaoob <addr>|storm */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "../lib/libqcel.c"
#include "../tests/target/qnum.h"

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "caps", *dev = "/dev/qcel/0";
    if (argc > 2 && argv[1][0] != 'f') dev = argv[2];
    int fd, rc = qcel_open(dev, &fd);
    if (rc) { fprintf(stderr, "qcel-ctl: cannot open %s (%d)\n", dev, rc); return 1; }
    if (!strcmp(cmd, "version")) {
        qcel_version_t v;
        if ((rc = qcel_version(fd, &v))) return 1;
        printf("abi %u.%u driver %u.%u pid %u\n", v.hdr.abi_major, v.hdr.abi_minor, v.driver_major, v.driver_minor, v.server_pid);
    } else if (!strcmp(cmd, "caps")) {
        qcel_caps_t c;
        if ((rc = qcel_caps(fd, &c))) return 1;
        printf("ops %#x queue_depth %u max_job_cycles %" PRIu64 " blocking_cycles %" PRIu64 " confine %s\n"
               "cost: macs/cycle %u dma bytes/cycle %u overhead %u sram %u refetch %u\n",
               c.ops, c.queue_depth, c.max_job_cycles, c.blocking_cycles, c.confine_mode ? "strict" : "open-contexts",
               c.macs_per_cycle, c.dma_bytes_per_cycle, c.job_overhead, c.sram_bytes, c.refetch_factor);
    } else if (!strcmp(cmd, "stats")) {
        qcel_stats_t t;
        unsigned i;
        if ((rc = qcel_stats(fd, &t))) return 1;
        printf("contexts %u buffers %u queued %u running %u\n"
               "jobs done %" PRIu64 " failed %" PRIu64 " faults %" PRIu64 " resets %" PRIu64 " kills %" PRIu64 "\n",
               t.contexts, t.buffers, t.queued, t.running, t.jobs_done, t.jobs_failed, t.faults, t.resets, t.kills);
        for (i = 0; i < t.n_prio && i < QCEL_STATS_PRIOS; i++) printf("queued at priority %u: %u\n", t.queued_by_prio[i].prio, t.queued_by_prio[i].count);
#ifdef QCEL_TEST_HOOKS
    } else if (!strcmp(cmd, "fault") && argc > 2) {
        const char *k = argv[2];
        uint32_t kind = !strcmp(k, "hang") ? QCEL_TEST_HANG : !strcmp(k, "badcqe") ? QCEL_TEST_BAD_CQE :
                        !strcmp(k, "dmaoob") ? QCEL_TEST_DMA_OOB : !strcmp(k, "storm") ? QCEL_TEST_IRQ_STORM : 0;
        unsigned long long addr = 0;
        if (argc > 3 && qnum(argv[3], 0, ~0ull, &addr)) { fprintf(stderr, "qcel-ctl: address must be a number\n"); return 2; }
        if (!kind || (rc = qcel_test(fd, kind, addr))) return 1;
        printf("armed %s for the next job\n", k);
#endif
    } else {
        fprintf(stderr, "usage: qcel-ctl [version|caps|stats] [device]\n");
        return 2;
    }
    return 0;
}
