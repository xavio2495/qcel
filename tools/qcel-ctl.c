/* qcel-ctl: show what a running driver reports. Usage: qcel-ctl [version|caps] [device] */
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "../lib/libqcel.c"

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "caps", *dev = argc > 2 ? argv[2] : "/dev/qcel/0";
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
    } else {
        fprintf(stderr, "usage: qcel-ctl [version|caps] [device]\n");
        return 2;
    }
    return 0;
}
