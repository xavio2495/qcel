/*
 * H5: with a secure-mode security policy, can a process of the driver's type reach anything beyond
 * what the policy grants it? Run as the driver type:  on -T qcel_drv_t h5_secpol_probe OWN_BAR FOREIGN_BAR FOREIGN_IRQ
 * Positive control: mapping its own BAR succeeds. Attempts that must be refused with EPERM:
 *   mapping another device's BAR, attaching an interrupt outside its range (EPERM), and attaching a
 *   path other than /dev/qcel/0 (EACCES or EPERM). Any other error is a FAIL, not a denial.
 * Prints "H5 ...: PASS|FAIL" lines; exit 0 only if all pass.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/mman.h>
#include <sys/neutrino.h>

static int failures;

static void check(const char *name, int ok, const char *detail)
{
    printf("H5 %s: %s %s\n", name, ok ? "PASS" : "FAIL", detail);
    if (!ok) failures++;
}

static int parse_u64(const char *s, uint64_t *v)
{
    char *end;
    errno = 0;
    *v = strtoull(s, &end, 0);
    return errno == 0 && end != s && *end == 0;
}

int main(int argc, char **argv)
{
    uint64_t own, foreign, irq;
    void *p;
    int id, e;
    dispatch_t *dpp;
    resmgr_connect_funcs_t cf;
    resmgr_io_funcs_t io;
    iofunc_attr_t attr;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 4 || !parse_u64(argv[1], &own) || !parse_u64(argv[2], &foreign) || !parse_u64(argv[3], &irq) || irq > 0x7fffffff) {
        printf("H5 setup: FAIL usage: h5_secpol_probe OWN_BAR FOREIGN_BAR FOREIGN_IRQ\n");
        return 2;
    }

    p = mmap_device_memory(NULL, 4096, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, own);
    check("own-bar-allowed", p != MAP_FAILED, p == MAP_FAILED ? strerror(errno) : "");

    p = mmap_device_memory(NULL, 4096, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, foreign);
    e = errno;
    check("foreign-bar-denied", p == MAP_FAILED && e == EPERM, p == MAP_FAILED ? strerror(e) : "mapped");

    id = InterruptAttachThread((int)irq, _NTO_INTR_FLAGS_TRK_MSK);
    e = errno;
    check("foreign-irq-denied", id == -1 && e == EPERM, id == -1 ? strerror(e) : "attached");
    if (id != -1) InterruptDetach(id);

    dpp = dispatch_create();
    if (!dpp) { printf("H5 setup: FAIL dispatch_create: %s\n", strerror(errno)); return 2; }
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &io);
    iofunc_attr_init(&attr, S_IFCHR | 0600, NULL, NULL);
    id = resmgr_attach(dpp, NULL, "/dev/qcel/1", _FTYPE_ANY, 0, &cf, &io, &attr);
    e = errno;
    /* a policy refusal of a path attach is reported as EACCES; for abilities it is EPERM */
    check("foreign-path-denied", id == -1 && (e == EACCES || e == EPERM), id == -1 ? strerror(e) : "attached");

    printf("H5 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
