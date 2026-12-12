/*
 * K2: can a launcher confine a driver process to its own device before the driver runs?
 *
 * Launcher role (no arguments): finds edu (1234:11e8) and its MSI vector, spawns itself held with
 * POSIX_SPAWN_HOLD as "probe", then, while the probe is stopped, sets for the root domain:
 *   mem_phys  allowed only on edu's BAR0 range
 *   interrupt allowed only on edu's MSI vector
 *   io        denied
 *   ...each with PROCMGR_AOP_LOCK so the probe cannot widen them,
 * resumes the probe with SIGCONT and collects its exit status.
 * Probe role: tries the allowed operations (must succeed) and forbidden ones (must fail):
 * mapping the VT-d registers and the AHCI controller's BAR, attaching an interrupt outside its range,
 * gaining I/O privilege, and re-granting itself mem_phys.
 * Prints "K2 ...: PASS|FAIL" lines; exit 0 only if every check passes.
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
#include <pci/cap_msi.h>
#include <pci/pci_ccode.h>

#define EDU_VID 0x1234
#define EDU_DID 0x11e8
#define VTD_REGS 0xfed90000ull
#define EDU_BAR_LEN 0x100000ull  /* fixed by QEMU's edu model */ /* QEMU intel-iommu register page */
#define PAGE 4096

extern char **environ;
static int failures;

static void check(const char *name, int ok, const char *detail)
{
    printf("K2 %s: %s %s\n", name, ok ? "PASS" : "FAIL", detail);
    if (!ok) failures++;
}

static void die(const char *what, int err)
{
    printf("K2 setup: FAIL %s: %s\n", what, strerror(err));
    exit(2);
}

/* Base of the first memory BAR of the first matching device, read from config space (needs no
   attach, so it works for devices another driver owns). Returns -1 if none is found. */
static int mem_bar_of(pci_vid_t vid, pci_did_t did, pci_ccode_t cc, uint64_t *base)
{
    pci_bdf_t bdf = pci_device_find(0, vid, did, cc);
    uint32_t lo, hi;
    if (bdf == PCI_BDF_NONE) return -1;
    for (unsigned off = 0x10; off <= 0x24; off += 4) {
        if (pci_device_cfg_rd32(bdf, off, &lo) != PCI_ERR_OK) return -1;
        if (lo & 1) continue;                                  /* I/O BAR */
        hi = 0;
        if ((lo & 6) == 4 && pci_device_cfg_rd32(bdf, off + 4, &hi) != PCI_ERR_OK) return -1; /* 64-bit */
        *base = ((uint64_t)hi << 32) | (lo & ~0xfu);
        if (*base) return 0;
        if ((lo & 6) == 4) off += 4;
    }
    return -1;
}

static int edu_msi_irq(pci_irq_t *irq)
{
    pci_err_t e;
    pci_cap_t cap = NULL;
    int nirq = 1, idx;
    pci_bdf_t bdf = pci_device_find(0, EDU_VID, EDU_DID, PCI_CCODE_ANY);
    pci_devhdl_t h = pci_device_attach(bdf, pci_attachFlags_EXCLUSIVE_OWNER, &e);
    if (!h) return -1;
    idx = pci_device_find_capid(bdf, CAPID_MSI);
    if (idx < 0 || pci_device_read_cap(bdf, &cap, (uint_t)idx) != PCI_ERR_OK) return -1;
    if (cap_msi_set_nirq(h, cap, 1) != PCI_ERR_OK || pci_device_cfg_cap_enable(h, pci_reqType_e_MANDATORY, cap) != PCI_ERR_OK) return -1;
    if (pci_device_read_irq(h, &nirq, irq) != PCI_ERR_OK || nirq < 1) return -1;
    pci_device_detach(h);
    return 0;
}

static int probe(uint64_t bar, uint64_t barlen, uint64_t ahci, int irq)
{
    char d[96];
    void *p;
    int id;

    p = mmap_device_memory(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, bar);
    check("own-bar-mappable", p != MAP_FAILED, p == MAP_FAILED ? strerror(errno) : "");
    p = mmap_device_memory(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, bar + barlen);
    snprintf(d, sizeof d, "(just past BAR0: %s)", p == MAP_FAILED ? strerror(errno) : "mapped");
    check("past-bar-refused", p == MAP_FAILED, d);
    p = mmap_device_memory(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, VTD_REGS);
    snprintf(d, sizeof d, "(IOMMU registers: %s)", p == MAP_FAILED ? strerror(errno) : "mapped");
    check("iommu-regs-refused", p == MAP_FAILED, d);
    p = mmap_device_memory(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, ahci);
    snprintf(d, sizeof d, "(AHCI BAR: %s)", p == MAP_FAILED ? strerror(errno) : "mapped");
    check("other-device-refused", p == MAP_FAILED, d);
    p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    check("dma-alloc-still-works", p != MAP_FAILED, p == MAP_FAILED ? strerror(errno) : "");

    id = InterruptAttachThread(irq, _NTO_INTR_FLAGS_TRK_MSK);
    check("own-irq-attachable", id != -1, id == -1 ? strerror(errno) : "");
    if (id != -1) InterruptDetach(id);
    id = InterruptAttachThread(irq + 1, _NTO_INTR_FLAGS_TRK_MSK);
    snprintf(d, sizeof d, "(irq %d: %s)", irq + 1, id == -1 ? strerror(errno) : "attached");
    check("other-irq-refused", id == -1, d);
    if (id != -1) InterruptDetach(id);

    {
        int r = ThreadCtl(_NTO_TCTL_IO, 0), e = errno;   /* capture errno before formatting it */
        check("io-privilege-refused", r == -1, r == -1 ? strerror(e) : "granted");
    }
    {
        /* procmgr_ability returns EOK or an error number (not -1) */
        int r = procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_MEM_PHYS, PROCMGR_AID_EOL);
        /* With the abilities locked the kernel may accept the call yet change nothing; what matters
           is that the IOMMU registers stay out of reach afterwards. */
        p = mmap_device_memory(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, VTD_REGS);
        printf("K2 info: self-grant of mem_phys returned %s\n", r == EOK ? "EOK" : strerror(r));
        check("cannot-widen-mem-phys", p == MAP_FAILED, p == MAP_FAILED ? "(IOMMU registers still refused)" : "IOMMU registers mapped");
    }
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    uint64_t bar = 0, barlen = EDU_BAR_LEN, ahci = 0;
    pci_irq_t irq;
    posix_spawnattr_t at;
    pid_t pid;
    int st, rc;
    char a1[32], a2[32], a3[32], a4[16];
    char *args[] = { argv[0], "probe", a1, a2, a3, a4, NULL };

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 6 && strcmp(argv[1], "probe") == 0)
        return probe(strtoull(argv[2], NULL, 0), strtoull(argv[3], NULL, 0), strtoull(argv[4], NULL, 0), atoi(argv[5]));

    if (mem_bar_of(EDU_VID, EDU_DID, PCI_CCODE_ANY, &bar)) die("edu BAR0", ENODEV);
    if (mem_bar_of(PCI_VID_ANY, PCI_DID_ANY, PCI_CCODE_STORAGE_SATA_AHCI_IF, &ahci)) die("AHCI BAR", ENODEV);
    if (edu_msi_irq(&irq)) die("edu MSI vector", EIO);
    printf("K2 info: edu BAR0 %#" PRIx64 "+%#" PRIx64 ", irq %d, AHCI BAR %#" PRIx64 "\n", bar, barlen, irq, ahci);
    snprintf(a1, sizeof a1, "%#" PRIx64, bar);
    snprintf(a2, sizeof a2, "%#" PRIx64, barlen);
    snprintf(a3, sizeof a3, "%#" PRIx64, ahci);
    snprintf(a4, sizeof a4, "%d", irq);

    if ((rc = posix_spawnattr_init(&at)) != 0) die("spawnattr_init", rc);
    if ((rc = posix_spawnattr_setxflags(&at, POSIX_SPAWN_HOLD)) != 0) die("setxflags HOLD", rc);
    if ((rc = posix_spawn(&pid, argv[0], NULL, &at, args, environ)) != 0) die("posix_spawn", rc);

    rc = procmgr_ability(pid,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK | PROCMGR_AID_MEM_PHYS,
            (uint64_t)bar, (uint64_t)(bar + barlen - 1),
        PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK | PROCMGR_AID_INTERRUPT,
            (uint64_t)irq, (uint64_t)irq,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_IO,
        PROCMGR_AID_EOL);
    if (rc != EOK) { kill(pid, SIGKILL); die("procmgr_ability on held child", rc == -1 ? errno : rc); }
    if (kill(pid, SIGCONT) == -1) { kill(pid, SIGKILL); die("resume probe", errno); }
    if (waitpid(pid, &st, 0) != pid) die("waitpid", errno);
    rc = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf("K2 result: %s (probe exit %d)\n", rc ? "PASS" : "FAIL", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    return rc ? 0 : 1;
}
