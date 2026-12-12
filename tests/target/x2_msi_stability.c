/*
 * X2 question: if a launcher enables MSI on a device, detaches, and a driver started afterwards
 * attaches and enables MSI again, is the system interrupt number the same each time?
 *
 * Launcher role (argument "detach" or "multi"): attaches edu as owner, enables one MSI vector, reads
 * its interrupt (A), then detaches ("detach") or keeps the attachment ("multi", where both sides
 * attach as multiple owners) and spawns itself as the driver.
 * Driver role: attaches, reads the interrupt without enabling anything (B), enables MSI again and
 * reads it (C), then raises 20 interrupts through edu and counts how many arrive on C.
 * Prints "X2 ...: PASS|FAIL" lines; exit 0 only if A == C and all 20 arrive (B is informational).
 */
#include <errno.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <pci/pci.h>
#include <pci/cap_msi.h>

#define EDU_VID 0x1234
#define EDU_DID 0x11e8
#define EDU_BAR_LEN 0x100000
#define EDU_IRQ_STATUS 0x24
#define EDU_IRQ_RAISE 0x60
#define EDU_IRQ_ACK 0x64
#define ROUNDS 20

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

static int enable_msi(pci_devhdl_t h, pci_bdf_t bdf)
{
    pci_cap_t cap = NULL;
    pci_cmd_t cmd;
    int idx = pci_device_find_capid(bdf, CAPID_MSI);
    if (idx < 0 || pci_device_read_cap(bdf, &cap, (uint_t)idx) != PCI_ERR_OK) return -1;
    if (cap_msi_set_nirq(h, cap, 1) != PCI_ERR_OK) return -1;
    if (pci_device_cfg_cap_enable(h, pci_reqType_e_MANDATORY, cap) != PCI_ERR_OK) return -1;
    if (pci_device_read_cmd(bdf, &cmd) != PCI_ERR_OK) return -1;
    return pci_device_write_cmd(h, cmd | 0x2 | 0x4 | 0x400, &cmd) == PCI_ERR_OK ? 0 : -1;
}

static int read_irq(pci_devhdl_t h)
{
    int n = 1;
    pci_irq_t irq[1];
    if (pci_device_read_irq(h, &n, irq) != PCI_ERR_OK || n < 1) return -1;
    return irq[0];
}

static int wait_irq(uint64_t ns)
{
    if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_INTR, NULL, &ns, NULL) == -1) return errno;
    return InterruptWait(0, NULL) == -1 ? errno : 0;
}

static int driver(int a, pci_attachFlags_t fl)
{
    pci_err_t e;
    pci_ba_t ba[6];
    int nba = 6, b, c, id, got = 0;
    volatile uint32_t *regs;
    char d[64];
    pci_bdf_t bdf = pci_device_find(0, EDU_VID, EDU_DID, PCI_CCODE_ANY);
    pci_devhdl_t h = pci_device_attach(bdf, fl, &e);
    if (!h) die("driver attach", e);
    if (pci_device_read_ba(h, &nba, ba, pci_reqType_e_UNSPECIFIED) != PCI_ERR_OK || nba < 1) die("read_ba", EIO);
    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) die("ThreadCtl", errno);
    regs = mmap_device_memory(NULL, EDU_BAR_LEN, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, ba[0].addr);
    if (regs == MAP_FAILED) die("mmap", errno);
    b = read_irq(h);
    /* After a detach the server disables MSI, so before re-enabling the device reports its INTx line. */
    printf("X2 info: launcher %d, driver before enable %d\n", a, b);
    if (enable_msi(h, bdf)) die("driver enable_msi", EIO);
    c = read_irq(h);
    snprintf(d, sizeof d, "(launcher %d, driver after enable %d)", a, c);
    check("vector-after-reenable-matches", c == a, d);
    id = InterruptAttachThread(c, _NTO_INTR_FLAGS_TRK_MSK);
    if (id == -1) die("InterruptAttachThread", errno);
    for (int i = 0; i < ROUNDS; i++) {
        regs[EDU_IRQ_RAISE / 4] = 1;
        if (wait_irq(1000000000ull) == 0) got++;
        regs[EDU_IRQ_ACK / 4] = regs[EDU_IRQ_STATUS / 4];
        InterruptUnmask(c, id);
    }
    snprintf(d, sizeof d, "(%d of %d)", got, ROUNDS);
    check("interrupts-delivered-to-driver", got == ROUNDS, d);
    InterruptDetach(id);
    pci_device_detach(h);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    pci_err_t e;
    pci_bdf_t bdf;
    pci_devhdl_t h;
    int a, multi, st, rc;
    pid_t pid;
    char a1[16];
    char *args[] = { argv[0], "driver", a1, NULL, NULL };

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 4 && strcmp(argv[1], "driver") == 0)
        return driver(atoi(argv[2]), strcmp(argv[3], "multi") == 0 ? pci_attachFlags_MULTI_OWNER : pci_attachFlags_EXCLUSIVE_OWNER);
    if (argc != 2 || (strcmp(argv[1], "detach") && strcmp(argv[1], "multi"))) die("usage: detach|multi", EINVAL);
    multi = strcmp(argv[1], "multi") == 0;
    bdf = pci_device_find(0, EDU_VID, EDU_DID, PCI_CCODE_ANY);
    if (bdf == PCI_BDF_NONE) die("edu not found", ENODEV);
    h = pci_device_attach(bdf, multi ? pci_attachFlags_MULTI_OWNER : pci_attachFlags_EXCLUSIVE_OWNER, &e);
    if (!h) die("launcher attach", e);
    if (enable_msi(h, bdf)) die("launcher enable_msi", EIO);
    a = read_irq(h);
    if (a < 0) die("launcher read_irq", EIO);
    printf("X2 info: mode %s, launcher sees irq %d\n", argv[1], a);
    if (!multi) pci_device_detach(h);
    snprintf(a1, sizeof a1, "%d", a);
    args[3] = argv[1];
    if ((rc = posix_spawn(&pid, argv[0], NULL, NULL, args, environ)) != 0) die("posix_spawn", rc);
    if (waitpid(pid, &st, 0) != pid) die("waitpid", errno);
    rc = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf("X2 msi-stability result (%s): %s (driver exit %d)\n", argv[1], rc ? "PASS" : "FAIL", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    if (multi) pci_device_detach(h);
    return rc ? 0 : 1;
}
