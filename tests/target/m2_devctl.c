/*
 * M2: the qcel server's resource manager answers two clients at once.
 * Run with the server up on /dev/qcel/0. One "M2 <check>: PASS|FAIL" line per check; exit 0 only if all pass.
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../../lib/include/qcel/qcel.h"

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("M2 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

int main(void)
{
    qcel_version_t v;
    qcel_caps_t c, c2;
    char msg[160];
    int a, b, rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    a = open("/dev/qcel/0", O_RDWR);
    b = open("/dev/qcel/0", O_RDWR);
    report("two-opens", a >= 0 && b >= 0 && a != b, "");
    if (a < 0 || b < 0) return 1;

    memset(&v, 0, sizeof v);
    rc = devctl(a, DCMD_QCEL_VERSION, &v, sizeof v, NULL);
    snprintf(msg, sizeof msg, "rc %d abi %u.%u size %u", rc, v.hdr.abi_major, v.hdr.abi_minor, v.hdr.size);
    report("version", rc == EOK && v.hdr.abi_major == QCEL_ABI_MAJOR && v.hdr.size == sizeof v, msg);

    memset(&c, 0, sizeof c);
    memset(&c2, 0, sizeof c2);
    rc = devctl(a, DCMD_QCEL_CAPS, &c, sizeof c, NULL);
    snprintf(msg, sizeof msg, "rc %d ops %#x depth %u max_job %llu B %llu macs/cycle %u", rc, c.ops, c.queue_depth,
             (unsigned long long)c.max_job_cycles, (unsigned long long)c.blocking_cycles, c.macs_per_cycle);
    report("caps", rc == EOK && c.ops == 7 && c.queue_depth > 0 && c.max_job_cycles > 0 &&
           c.blocking_cycles == c.max_job_cycles * c.queue_depth && c.macs_per_cycle > 0, msg);
    rc = devctl(b, DCMD_QCEL_CAPS, &c2, sizeof c2, NULL);
    report("second-client-same-caps", rc == EOK && memcmp(&c, &c2, sizeof c) == 0, "");

    rc = devctl(a, DCMD_QCEL_CAPS, &c2, 8, NULL);
    snprintf(msg, sizeof msg, "rc %d", rc);
    report("short-buffer-refused", rc == EINVAL, msg);
    rc = devctl(a, DCMD_QCEL_SUBMIT, &c2, sizeof c2, NULL);
    snprintf(msg, sizeof msg, "rc %d", rc);
    report("unimplemented-refused", rc != EOK, msg);

    close(a);
    rc = devctl(b, DCMD_QCEL_VERSION, &v, sizeof v, NULL);
    report("survives-peer-close", rc == EOK, "");
    close(b);
    printf("M2 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
