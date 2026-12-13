#include "corral.h"
#include <errno.h>
#include <inttypes.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/slog2.h>
#include <pci/cap_msi.h>

#define PCI_CMD_MEM 0x2
#define PCI_CMD_BUSMASTER 0x4
#define PCI_CMD_INTX_DISABLE 0x400

static int fail(const char *what, int err)
{
    corral_log(SLOG2_ERROR, "pci: %s failed (%d)", what, err);
    return err ? -err : -EIO;
}

int corral_pci_open(struct corral_hw *hw, pci_bdf_t bdf, uint16_t vid, uint16_t did, unsigned idx, unsigned want_vectors)
{
    pci_err_t perr;
    pci_ba_t ba[6];
    pci_cmd_t cmd;
    pci_cap_t cap = NULL;
    pci_irq_t irq[CORRAL_MAX_VECTORS];
    int nba = 6, nirq = CORRAL_MAX_VECTORS, capidx, i;
    unsigned supported;
    void *m;

    memset(hw, 0, sizeof *hw);
    hw->bdf = bdf != PCI_BDF_NONE ? bdf : pci_device_find(idx, vid, did, PCI_CCODE_ANY);
    if (hw->bdf == PCI_BDF_NONE) return fail("device not found", ENODEV);
    {   /* whichever way it was named, it must be the device the driver was written for */
        pci_vid_t v = 0; pci_did_t d = 0;
        if (pci_device_read_vid(hw->bdf, &v) != PCI_ERR_OK || pci_device_read_did(hw->bdf, &d) != PCI_ERR_OK ||
            v != vid || d != did) return fail("device is not the expected model", ENODEV);
    }
    hw->hdl = pci_device_attach(hw->bdf, pci_attachFlags_EXCLUSIVE_OWNER, &perr);
    if (!hw->hdl) return fail("attach", (int)perr);

    if (pci_device_read_ba(hw->hdl, &nba, ba, pci_reqType_e_UNSPECIFIED) != PCI_ERR_OK || nba < 1)
        return fail("read_ba", EIO);
    /* the register window must be present, memory-mapped and big enough for the register file */
    if (ba[0].size < 4096 || ba[0].size > (1u << 24)) return fail("BAR0 size", EINVAL);
    hw->bar0_len = (uint32_t)ba[0].size;
    hw->bar0_phys = (uint64_t)ba[0].addr;
    m = mmap_device_memory(NULL, hw->bar0_len, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, ba[0].addr);
    if (m == MAP_FAILED) return fail("mmap_device_memory", errno);
    hw->bar0 = m;

    capidx = pci_device_find_capid(hw->bdf, CAPID_MSI);
    if (capidx < 0) return fail("no MSI capability", ENOTSUP);
    if (pci_device_read_cap(hw->bdf, &cap, (uint_t)capidx) != PCI_ERR_OK) return fail("read_cap", EIO);
    supported = cap_msi_get_nirq(cap);
    if (supported < want_vectors) return fail("device offers too few MSI vectors", ENOTSUP);
    if (cap_msi_set_nirq(hw->hdl, cap, want_vectors) != PCI_ERR_OK) return fail("cap_msi_set_nirq", EIO);
    if (pci_device_cfg_cap_enable(hw->hdl, pci_reqType_e_MANDATORY, cap) != PCI_ERR_OK) return fail("cap_enable", EIO);
    /* after the MSI capability is enabled (enabling it rewrites the command word): memory, bus master
       (an MSI is a memory write by the device) and INTx off */
    if (pci_device_read_cmd(hw->bdf, &cmd) != PCI_ERR_OK) return fail("read_cmd", EIO);
    if (pci_device_write_cmd(hw->hdl, cmd | PCI_CMD_MEM | PCI_CMD_BUSMASTER | PCI_CMD_INTX_DISABLE, &cmd) != PCI_ERR_OK)
        return fail("write_cmd", EIO);

    if (pci_device_read_irq(hw->hdl, &nirq, irq) != PCI_ERR_OK || nirq < (int)want_vectors || nirq > CORRAL_MAX_VECTORS)
        return fail("read_irq", EIO);
    hw->nvec = nirq;
    for (i = 0; i < nirq; i++) hw->irq[i] = (int)irq[i];

    corral_log(SLOG2_INFO, "pci: device %x:%x.%x BAR0 %#" PRIx64 " len %u, %d MSI vectors",
             PCI_BUS(hw->bdf), PCI_DEV(hw->bdf), PCI_FUNC(hw->bdf), hw->bar0_phys, hw->bar0_len, hw->nvec);
    return 0;
}

void corral_pci_close(struct corral_hw *hw)
{
    if (hw->bar0) munmap_device_memory((void *)hw->bar0, hw->bar0_len);
    if (hw->hdl) pci_device_detach(hw->hdl);
    memset(hw, 0, sizeof *hw);
}
