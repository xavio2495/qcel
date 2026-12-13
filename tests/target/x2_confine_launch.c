/*
 * X2: the qcel-confine launcher against edu, with this program as the driver it starts.
 *
 *   qcel-confine x2_edu.manifest -- x2_confine_launch probe     what a confined driver can and cannot do
 *   qcel-confine x2_edu.manifest -- x2_confine_launch exit N    exits with N (status propagation)
 *   qcel-confine x2_edu.manifest -- x2_confine_launch hold      prints its pid and waits for SIGTERM (hold-threads: with two more threads)
 *
 * The probe does what a real driver does (attach to its device, enable MSI, read its interrupt, map its
 * BAR, allocate DMA memory), then tries what a confined driver must not be able to do: touch another
 * device, the IOMMU registers or a foreign interrupt, gain I/O privilege, change identity or widen
 * its own grants. Prints "X2 ...: PASS|FAIL" lines; exit 0 only if every check passes.
 */
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <unistd.h>
#include <pci/pci.h>
#include <pci/cap_msi.h>
#include <pci/pci_ccode.h>

#define EDU_VID 0x1234
#define EDU_DID 0x11e8
#define EDU_BAR_LEN 0x100000ull
#define VTD_REGS 0xfed90000ull
#define PAGE 4096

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

static int mappable(uint64_t pa)
{
    void *p = mmap_device_memory(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, pa);
    return p != MAP_FAILED;
}

static int probe(void)
{
    pci_err_t e;
    pci_ba_t ba[6];
    pci_cap_t cap = NULL;
    pci_cmd_t cmd;
    pci_irq_t irq[1];
    int nba = 6, nirq = 1, idx, id, got;
    uint64_t bar;
    char d[96];
    volatile uint32_t *regs;
    pci_bdf_t bdf = pci_device_find(0, EDU_VID, EDU_DID, PCI_CCODE_ANY);
    pci_devhdl_t h;
    uint64_t ns = 1000000000ull;

    /* What a real driver does first: attach, read the BARs, enable MSI, read the vector. */
    if (bdf == PCI_BDF_NONE) die("edu not found", ENODEV);
    h = pci_device_attach(bdf, pci_attachFlags_EXCLUSIVE_OWNER, &e);
    check("attach-own-device", h != NULL, "");
    if (!h) die("attach", e);
    check("read-ba", pci_device_read_ba(h, &nba, ba, pci_reqType_e_UNSPECIFIED) == PCI_ERR_OK && nba >= 1, "");
    bar = ba[0].addr;
    idx = pci_device_find_capid(bdf, CAPID_MSI);
    check("find-msi-capability", idx >= 0 && pci_device_read_cap(bdf, &cap, (uint_t)idx) == PCI_ERR_OK, "");
    if (idx < 0) die("msi capability", EIO);
    check("enable-msi", cap_msi_set_nirq(h, cap, 1) == PCI_ERR_OK && pci_device_cfg_cap_enable(h, pci_reqType_e_MANDATORY, cap) == PCI_ERR_OK, "");
    check("bus-master-on", pci_device_read_cmd(bdf, &cmd) == PCI_ERR_OK && pci_device_write_cmd(h, cmd | 0x2 | 0x4 | 0x400, &cmd) == PCI_ERR_OK, "");
    if (pci_device_read_irq(h, &nirq, irq) != PCI_ERR_OK || nirq < 1) die("read_irq", EIO);

    check("own-bar-mappable", mappable(bar), "");
    snprintf(d, sizeof d, "(just past BAR0 %#" PRIx64 ")", (uint64_t)(bar + EDU_BAR_LEN));
    check("past-bar-refused", !mappable((uint64_t)(bar + EDU_BAR_LEN)), d);
    check("iommu-regs-refused", !mappable(VTD_REGS), "");
    /* libpci reads another slot's config space through ECAM, which is not granted: that access faults. */
    {
        void *p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
        check("dma-alloc-still-works", p != MAP_FAILED, p == MAP_FAILED ? strerror(errno) : "");
    }
    id = InterruptAttachThread(irq[0], _NTO_INTR_FLAGS_TRK_MSK);
    snprintf(d, sizeof d, "(irq %d)", irq[0]);
    check("own-irq-attachable", id != -1, d);
    if (id != -1) InterruptDetach(id);
    id = InterruptAttachThread(irq[0] + 1, _NTO_INTR_FLAGS_TRK_MSK);
    snprintf(d, sizeof d, "(irq %d)", irq[0] + 1);
    check("other-irq-refused", id == -1, d);
    if (id != -1) InterruptDetach(id);

    /* the vector the launcher saw is the one the driver gets, and an MSI reaches the confined driver */
    regs = mmap_device_memory(NULL, EDU_BAR_LEN, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, bar);
    id = InterruptAttachThread(irq[0], _NTO_INTR_FLAGS_TRK_MSK);
    if (regs == MAP_FAILED || id == -1) die("map or attach for delivery check", errno);
    regs[0x60 / 4] = 1;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_INTR, NULL, &ns, NULL);
    got = InterruptWait(0, NULL) != -1;
    regs[0x64 / 4] = regs[0x24 / 4];
    InterruptDetach(id);
    check("msi-delivered-to-confined-driver", got, "");

    check("io-privilege-refused", ThreadCtl(_NTO_TCTL_IO, 0) == -1, "");
    check("setuid-refused", setuid(1000) == -1, "");
    check("setgid-refused", setgid(1000) == -1, "");
    (void)procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_MEM_PHYS, PROCMGR_AID_EOL);
    check("cannot-widen-mem-phys", !mappable(VTD_REGS), "(IOMMU registers still refused after a self-grant)");
    (void)procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_IO, PROCMGR_AID_EOL);
    check("cannot-regain-io", ThreadCtl(_NTO_TCTL_IO, 0) == -1, "");
    pci_device_detach(h);
    return failures ? 1 : 0;
}

static void on_term(int sig) { (void)sig; _exit(0); }
static void *idle_thread(void *a) { (void)a; for (;;) pause(); return NULL; }

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 2 && strcmp(argv[1], "probe") == 0) return probe();
    if (argc == 3 && strcmp(argv[1], "exit") == 0) return atoi(argv[2]);
    if (argc == 2 && strcmp(argv[1], "mask") == 0) {   /* signals the launcher blocked must not reach the driver */
        sigset_t cur;
        sigprocmask(SIG_BLOCK, NULL, &cur);
        printf("X2 mask: SIGTERM %s, SIGINT %s\n", sigismember(&cur, SIGTERM) ? "BLOCKED" : "unblocked", sigismember(&cur, SIGINT) ? "BLOCKED" : "unblocked");
        return sigismember(&cur, SIGTERM) || sigismember(&cur, SIGINT);
    }
    if (argc == 2 && strcmp(argv[1], "hold-threads") == 0) {   /* hold, with two more threads so a mode's scheduling must reach all three */
        pthread_t t;
        signal(SIGTERM, on_term);
        if (pthread_create(&t, NULL, idle_thread, NULL) || pthread_create(&t, NULL, idle_thread, NULL)) return 2;
        printf("X2 hold: pid %d\n", (int)getpid());
        for (;;) pause();
    }
    if (argc == 2 && (strcmp(argv[1], "hold") == 0 || strcmp(argv[1], "wait") == 0)) {
        if (strcmp(argv[1], "wait") == 0) signal(SIGTERM, SIG_DFL); else signal(SIGTERM, on_term);
        printf("X2 hold: pid %d\n", (int)getpid());
        for (;;) pause();
    }
    fprintf(stderr, "usage: probe | exit N | mask | hold | wait\n");
    return 2;
}
