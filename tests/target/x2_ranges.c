/*
 * X2 question: how do several SUBRANGE grants of the same ability combine on a held child?
 *
 * The launcher spawns itself held as "probe" and grants mem_phys on two ranges (edu BAR0 and the
 * AHCI BAR), either in ONE procmgr_ability call ("single") or in TWO calls ("split"), each with LOCK.
 * The probe then maps both ranges (must succeed) and the IOMMU registers (must fail).
 * Measured: one call with both ranges grants both; two calls return EOK but the second range is not granted.
 * The launcher therefore groups ranges per ability. This test exits 0 only if both of those hold, so a
 * kernel that starts accumulating ranges across calls shows up here. Prints "X2 ..." lines.
 */
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pci/pci.h>
#include <pci/pci_ccode.h>

#define EDU_VID 0x1234
#define EDU_DID 0x11e8
#define VTD_REGS 0xfed90000ull
#define PAGE 4096
#define MEMPHYS(extra) (PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK | PROCMGR_AID_MEM_PHYS | (extra))

extern char **environ;
static int failures;

static void check(const char *name, int ok, const char *detail)
{
    printf("X2 %s: %s %s\n", name, ok ? "PASS" : "FAIL", detail);
    if (!ok) failures++;
}

static void die(const char *what, int err)
{
    printf("X2 setup: FAIL %s: %s\n", what, strerror(err));
    exit(2);
}

static int mem_bar_of(pci_vid_t vid, pci_did_t did, pci_ccode_t cc, uint64_t *base)
{
    pci_bdf_t bdf = pci_device_find(0, vid, did, cc);
    uint32_t lo, hi;
    if (bdf == PCI_BDF_NONE) return -1;
    for (unsigned off = 0x10; off <= 0x24; off += 4) {
        if (pci_device_cfg_rd32(bdf, off, &lo) != PCI_ERR_OK) return -1;
        if (lo & 1) continue;
        hi = 0;
        if ((lo & 6) == 4 && pci_device_cfg_rd32(bdf, off + 4, &hi) != PCI_ERR_OK) return -1;
        *base = ((uint64_t)hi << 32) | (lo & ~0xfu);
        if (*base) return 0;
        if ((lo & 6) == 4) off += 4;
    }
    return -1;
}

static int mappable(uint64_t pa)
{
    void *p = mmap_device_memory(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, pa);
    return p != MAP_FAILED;
}

static int probe(uint64_t a, uint64_t b)
{
    check("first-range-mappable", mappable(a), "");
    check("second-range-mappable", mappable(b), "");
    check("iommu-regs-refused", !mappable(VTD_REGS), "");
    return failures ? 1 : 0;
}

static int run(const char *self, const char *mode, uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
    posix_spawnattr_t at;
    pid_t pid;
    int st, rc;
    char a1[32], a2[32];
    char *args[] = { (char *)self, "probe", a1, a2, NULL };

    snprintf(a1, sizeof a1, "%#" PRIx64, a);
    snprintf(a2, sizeof a2, "%#" PRIx64, b);
    if (posix_spawnattr_init(&at) || posix_spawnattr_setxflags(&at, POSIX_SPAWN_HOLD)) die("spawnattr", EIO);
    if ((rc = posix_spawn(&pid, self, NULL, &at, args, environ)) != 0) die("posix_spawn", rc);
    if (strcmp(mode, "single") == 0) {
        rc = procmgr_ability(pid, MEMPHYS(0), a, a + alen - 1, MEMPHYS(0), b, b + blen - 1, PROCMGR_AID_EOL);
    } else {
        rc = procmgr_ability(pid, MEMPHYS(0), a, a + alen - 1, PROCMGR_AID_EOL);
        if (rc == EOK) rc = procmgr_ability(pid, MEMPHYS(0), b, b + blen - 1, PROCMGR_AID_EOL);
    }
    printf("X2 info: %s grant returned %s\n", mode, rc == EOK ? "EOK" : strerror(rc));
    if (rc != EOK) { kill(pid, SIGKILL); waitpid(pid, &st, 0); return 1; }
    kill(pid, SIGCONT);
    if (waitpid(pid, &st, 0) != pid) die("waitpid", errno);
    rc = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf("X2 ranges result (%s): %s\n", mode, rc ? "PASS" : "FAIL");
    return rc ? 0 : 1;
}

int main(int argc, char **argv)
{
    uint64_t a, b;
    int r1, r2;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 4 && strcmp(argv[1], "probe") == 0) return probe(strtoull(argv[2], NULL, 0), strtoull(argv[3], NULL, 0));
    if (mem_bar_of(EDU_VID, EDU_DID, PCI_CCODE_ANY, &a)) die("edu BAR0", ENODEV);
    if (mem_bar_of(PCI_VID_ANY, PCI_DID_ANY, PCI_CCODE_STORAGE_SATA_AHCI_IF, &b)) die("AHCI BAR", ENODEV);
    r1 = run(argv[0], "single", a, 0x100000, b, PAGE);
    r2 = run(argv[0], "split", a, 0x100000, b, PAGE);
    printf("X2 ranges: %s (one call grants both ranges; separate calls lose the second)\n", r1 == 0 && r2 != 0 ? "PASS" : "FAIL");
    return !(r1 == 0 && r2 != 0);
}
