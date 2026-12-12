/*
 * K1: does an MSI from a PCI device reach an interrupt thread with VT-d interrupt remapping on?
 *
 * Uses QEMU's "edu" device: writing a value to its IRQ_RAISE register (0x60) ORs it into IRQ_STATUS
 * (0x24) and raises its interrupt (MSI when the MSI capability is enabled); writing IRQ_ACK (0x64)
 * clears those bits. The test enables one MSI vector through the PCI server, attaches an interrupt
 * thread, then raises N interrupts one at a time. Each must arrive (bounded wait), carry the status
 * value that was raised, and be acknowledged. Prints "K1 ...: PASS|FAIL" lines; exit 0 only if all pass.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <time.h>
#include <pci/pci.h>
#include <pci/cap_msi.h>

#define EDU_VID 0x1234
#define EDU_DID 0x11e8
#define EDU_BAR_LEN 0x100000
#define EDU_IRQ_STATUS 0x24
#define EDU_IRQ_RAISE 0x60
#define EDU_IRQ_ACK 0x64
#define PCI_CMD_MEM 0x2
#define PCI_CMD_BUSMASTER 0x4
#define PCI_CMD_INTX_DISABLE 0x400
#define ROUNDS 1000

static volatile uint32_t *regs;

static void die(const char *what, int err)
{
    printf("K1 setup: FAIL %s: %s\n", what, strerror(err));
    exit(2);
}

static int first_err;

/* Waits up to `ns` for the attached interrupt. 0 when it arrived; otherwise the error (ETIMEDOUT
   when nothing came). The bound comes from TimerTimeout; InterruptWait's own timeout is not used. */
static int wait_irq(uint64_t ns)
{
    if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_INTR, NULL, &ns, NULL) == -1) return errno;
    if (InterruptWait(0, NULL) == -1) {
        if (!first_err && errno != ETIMEDOUT) first_err = errno;
        return errno;
    }
    return 0;
}

int main(void)
{
    pci_bdf_t bdf;
    pci_devhdl_t hdl;
    pci_err_t perr;
    pci_ba_t ba[6];
    pci_cap_t cap = NULL;
    pci_cmd_t cmd;
    pci_irq_t irq[1];
    int nba = 6, nirq = 1, idx, id, i, got = 0, wrong = 0, lost = 0, spurious = 0;
    uint32_t want, status;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) die("ThreadCtl(_NTO_TCTL_IO)", errno);
    bdf = pci_device_find(0, EDU_VID, EDU_DID, PCI_CCODE_ANY);
    if (bdf == PCI_BDF_NONE) die("edu device not found", ENODEV);
    hdl = pci_device_attach(bdf, pci_attachFlags_EXCLUSIVE_OWNER, &perr);
    if (!hdl) die("pci_device_attach", perr);
    if (pci_device_read_ba(hdl, &nba, ba, pci_reqType_e_UNSPECIFIED) != PCI_ERR_OK || nba < 1) die("read_ba", EIO);
    regs = mmap_device_memory(NULL, EDU_BAR_LEN, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, ba[0].addr);
    if (regs == MAP_FAILED) die("mmap_device_memory", errno);

    idx = pci_device_find_capid(bdf, CAPID_MSI);
    if (idx < 0) die("no MSI capability", ENOTSUP);
    if ((perr = pci_device_read_cap(bdf, &cap, (uint_t)idx)) != PCI_ERR_OK) die("read_cap", perr);
    if ((perr = cap_msi_set_nirq(hdl, cap, 1)) != PCI_ERR_OK) die("cap_msi_set_nirq", perr);
    if ((perr = pci_device_cfg_cap_enable(hdl, pci_reqType_e_MANDATORY, cap)) != PCI_ERR_OK) die("cap enable", perr);
    if (!pci_device_cfg_cap_isenabled(hdl, cap)) die("MSI not enabled after enable", EIO);
    /* INTx off, so the only way an interrupt can arrive is the MSI. An MSI is a memory write by the
       device, so bus mastering must be on or the write (and the interrupt) is dropped. */
    if (pci_device_read_cmd(bdf, &cmd) != PCI_ERR_OK) die("read_cmd", EIO);
    if (pci_device_write_cmd(hdl, cmd | PCI_CMD_MEM | PCI_CMD_BUSMASTER | PCI_CMD_INTX_DISABLE, &cmd) != PCI_ERR_OK) die("write_cmd", EIO);
    if ((perr = pci_device_read_irq(hdl, &nirq, irq)) != PCI_ERR_OK || nirq < 1) die("read_irq", perr ? perr : EIO);
    printf("K1 info: edu at %x:%x.%x, MSI enabled, vector irq %d\n", PCI_BUS(bdf), PCI_DEV(bdf), PCI_FUNC(bdf), irq[0]);

    id = InterruptAttachThread(irq[0], _NTO_INTR_FLAGS_TRK_MSK);
    if (id == -1) die("InterruptAttachThread", errno);

    /* nothing should be pending before the first raise */
    if (wait_irq(100000000ull) == 0) { spurious++; regs[EDU_IRQ_ACK / 4] = regs[EDU_IRQ_STATUS / 4]; InterruptUnmask(irq[0], id); }

    for (i = 0; i < ROUNDS; i++) {
        want = (uint32_t)(i & 0xffff) << 8 | 1u;
        regs[EDU_IRQ_RAISE / 4] = want;
        if (wait_irq(1000000000ull) != 0) { lost++; regs[EDU_IRQ_ACK / 4] = want; continue; }
        status = regs[EDU_IRQ_STATUS / 4];
        if (status != want) wrong++;
        regs[EDU_IRQ_ACK / 4] = status;
        got++;
        if (InterruptUnmask(irq[0], id) == -1) die("InterruptUnmask", errno);
    }
    if (wait_irq(100000000ull) == 0) spurious++;

    if (first_err) printf("K1 info: first InterruptWait error: %s\n", strerror(first_err));
    printf("K1 delivered: %s %d of %d interrupts\n", got == ROUNDS ? "PASS" : "FAIL", got, ROUNDS);
    printf("K1 status-matches: %s %d mismatched\n", wrong == 0 ? "PASS" : "FAIL", wrong);
    printf("K1 none-lost: %s %d lost\n", lost == 0 ? "PASS" : "FAIL", lost);
    printf("K1 none-spurious: %s %d spurious\n", spurious == 0 ? "PASS" : "FAIL", spurious);
    InterruptDetach(id);
    pci_device_detach(hdl);
    i = got == ROUNDS && !wrong && !lost && !spurious;
    printf("K1 result: %s\n", i ? "PASS" : "FAIL");
    return i ? 0 : 1;
}
