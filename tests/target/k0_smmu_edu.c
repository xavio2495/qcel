/*
 * K0: does smmuman confine a PCI device's DMA on this machine?
 *
 * Uses QEMU's "edu" device (1234:11e8), whose DMA engine copies between guest memory and a
 * 4 KiB on-device buffer at device address 0x40000. The device is attached to one SMMU object
 * that maps buffer A only. Checks, in order:
 *   1. DMA A -> device -> A+half succeeds and the data round-trips;
 *   2. DMA device -> B (never mapped) is blocked, B is untouched, and a transgression report
 *      names B's address and the edu device;
 *   3. after re-arming the one-shot notification, a second blocked DMA is reported too;
 *   4. after A's mapping is removed, DMA device -> A is blocked (removal takes effect).
 * Prints one "K0 <check>: PASS|FAIL ..." line per check and exits 0 only if all pass.
 * Waits are bounded so a missing report fails the check instead of hanging; nothing is timed.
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
#include <smmu.h>

#define EDU_VID 0x1234
#define EDU_DID 0x11e8
#define EDU_BAR_LEN 0x100000
#define EDU_DMA_SRC 0x80
#define EDU_DMA_DST 0x88
#define EDU_DMA_CNT 0x90
#define EDU_DMA_CMD 0x98
#define EDU_CMD_START 0x1
#define EDU_CMD_TO_RAM 0x2
#define EDU_DEV_BUF 0x40000
#define BUF_LEN 4096
#define PCI_CMD_MEM 0x2
#define PCI_CMD_BUSMASTER 0x4
#define PULSE_FAULT (_PULSE_CODE_MINAVAIL + 1)

static int failures;

static void report(const char *check, int ok, const char *detail)
{
    printf("K0 %s: %s%s%s\n", check, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static void die(const char *what)
{
    printf("K0 setup: FAIL %s: %s\n", what, strerror(errno));
    exit(2);
}

static volatile uint8_t *regs;

static void wr64(unsigned off, uint64_t v) { *(volatile uint64_t *)(regs + off) = v; }
static uint64_t rd64(unsigned off) { return *(volatile uint64_t *)(regs + off); }

/* Starts one edu DMA and waits for the engine to go idle; edu completes even when the IOMMU blocks it. */
static int edu_dma(uint64_t src, uint64_t dst, uint64_t cnt, int to_ram)
{
    int spins;
    wr64(EDU_DMA_SRC, src);
    wr64(EDU_DMA_DST, dst);
    wr64(EDU_DMA_CNT, cnt);
    wr64(EDU_DMA_CMD, EDU_CMD_START | (to_ram ? EDU_CMD_TO_RAM : 0));
    for (spins = 0; spins < 1000000; spins++) {
        if (!(rd64(EDU_DMA_CMD) & EDU_CMD_START)) return 0;
        sched_yield();
    }
    return -1;
}

static void *dma_alloc(uint64_t *phys)
{
    off64_t off;
    void *p = mmap(NULL, BUF_LEN, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    if (p == MAP_FAILED) die("mmap dma buffer");
    if (posix_mem_offset64(p, BUF_LEN, &off, NULL, NULL) != 0) die("posix_mem_offset64");
    *phys = (uint64_t)off;
    return p;
}

/* Waits up to 2 s for a fault pulse, then drains one transgression record into *st. */
static int wait_fault(int chid, struct smmu_status *st)
{
    struct _pulse pulse;
    uint64_t ns = 2000000000ull;
    memset(st, 0, sizeof *st);
    for (;;) {
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
        if (MsgReceivePulse(chid, &pulse, sizeof pulse, NULL) == -1) return -1;
        if (pulse.code == PULSE_FAULT) break;
    }
    return smmu_xfer_status(st) == 1 ? 0 : -1;
}

static int is_edu(const struct smmu_status *st, pci_bdf_t bdf)
{
    return st->devid.type == SDT_PCI && st->devid.pci.bus == PCI_BUS(bdf) &&
           st->devid.pci.dev == PCI_DEV(bdf) && st->devid.pci.func == PCI_FUNC(bdf);
}

int main(void)
{
    pci_bdf_t bdf;
    pci_devhdl_t hdl;
    pci_err_t perr;
    pci_ba_t ba[6];
    pci_cmd_t cmd;
    int nba = 6, i, chid, coid, ok, rc;
    struct smmu_object *obj;
    struct smmu_map_entry ent;
    struct smmu_status st;
    struct sigevent ev;
    uint64_t pa, pb;
    uint8_t *a, *b;
    char msg[160];

    setvbuf(stdout, NULL, _IOLBF, 0);
    bdf = pci_device_find(0, EDU_VID, EDU_DID, PCI_CCODE_ANY);
    if (bdf == PCI_BDF_NONE) { errno = ENODEV; die("edu device not found"); }
    hdl = pci_device_attach(bdf, pci_attachFlags_EXCLUSIVE_OWNER, &perr);
    if (!hdl) { errno = perr; die("pci_device_attach"); }
    if (pci_device_read_ba(hdl, &nba, ba, pci_reqType_e_UNSPECIFIED) != PCI_ERR_OK || nba < 1) die("read_ba");
    regs = mmap_device_memory(NULL, EDU_BAR_LEN, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, ba[0].addr);
    if (regs == MAP_FAILED) die("mmap_device_memory");
    if (pci_device_read_cmd(bdf, &cmd) != PCI_ERR_OK) die("read_cmd");
    if (pci_device_write_cmd(hdl, cmd | PCI_CMD_MEM | PCI_CMD_BUSMASTER, &cmd) != PCI_ERR_OK) die("write_cmd");
    printf("K0 info: edu at %x:%x.%x BAR0 %#" PRIx64 "\n", PCI_BUS(bdf), PCI_DEV(bdf), PCI_FUNC(bdf), (uint64_t)ba[0].addr);

    a = dma_alloc(&pa);
    b = dma_alloc(&pb);
    printf("K0 info: buffer A pa %#" PRIx64 ", buffer B pa %#" PRIx64 "\n", pa, pb);

    if (smmu_init(0) < 0) die("smmu_init");
    obj = smmu_obj_create(SOCF_NONE);
    if (!obj) die("smmu_obj_create");
    /* Mappings first, then the device: smmu-vtd builds the device's context entry from the object's
       existing page tables, and with no mapping yet it leaves the device in pass-through while still
       returning success. */
    ent.phys = pa;
    ent.len = BUF_LEN;
    if (smmu_mapping_add(obj, SMF_READ | SMF_WRITE, 0, 1, &ent, 0) < 0) die("smmu_mapping_add A");
#ifdef K0_DEVICE_BY_MMIO
    /* On Arm smmuman is told the device's StreamID in its configuration, by the device's register window (it has no way to derive a
       StreamID from a PCI address there); the device is then added by that window. */
    rc = smmu_device_add_mmio(obj, ba[0].addr, EDU_BAR_LEN);
    if (rc < 0) die("smmu_device_add_mmio");
#else
    rc = smmu_device_add_pci(obj, PCI_BUS(bdf), PCI_DEV(bdf), PCI_FUNC(bdf));
    if (rc < 0) die("smmu_device_add_pci");
#endif

    chid = ChannelCreate(_NTO_CHF_PRIVATE);
    coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (chid == -1 || coid == -1) die("channel");
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_FAULT, 0);
    if (MsgRegisterEvent(&ev, _NTO_REGEVENT_ALLOW_ANY_SERVER) == -1) die("MsgRegisterEvent");
    if (smmu_xfer_notify(&ev) == -1) die("smmu_xfer_notify");

    /* 1. mapped buffer: A[0..half) -> device -> A[half..) */
    for (i = 0; i < BUF_LEN / 2; i++) { a[i] = (uint8_t)(i * 7 + 1); a[BUF_LEN / 2 + i] = 0; }
    ok = edu_dma(pa, EDU_DEV_BUF, BUF_LEN / 2, 0) == 0 && edu_dma(EDU_DEV_BUF, pa + BUF_LEN / 2, BUF_LEN / 2, 1) == 0 &&
         memcmp(a, a + BUF_LEN / 2, BUF_LEN / 2) == 0;
    report("mapped-dma", ok, ok ? "round trip through the device matches" : "data did not round-trip");

    /* 2. unmapped buffer: device -> B must be blocked and reported */
    memset(b, 0xA5, BUF_LEN);
    ok = edu_dma(EDU_DEV_BUF, pb, BUF_LEN / 2, 1) == 0;
    for (i = 0; ok && i < BUF_LEN; i++) ok = b[i] == 0xA5;
    report("unmapped-blocked", ok, ok ? "buffer B untouched" : "buffer B was written");
    ok = wait_fault(chid, &st) == 0;
    snprintf(msg, sizeof msg, "fault_addr %#" PRIx64 " devid type %u flags %#x", st.fault_addr, st.devid.type, st.flags);
    report("unmapped-reported", ok && (st.fault_addr & ~0xfffull) == pb && is_edu(&st, bdf), msg);

    /* 3. notification is one-shot: re-arm, fault again */
    if (smmu_xfer_notify(&ev) == -1) die("smmu_xfer_notify re-arm");
    ok = edu_dma(pb, EDU_DEV_BUF, 64, 0) == 0 && wait_fault(chid, &st) == 0;
    snprintf(msg, sizeof msg, "fault_addr %#" PRIx64, st.fault_addr);
    report("second-fault-after-rearm", ok && (st.fault_addr & ~0xfffull) == pb && is_edu(&st, bdf), msg);

    /* 4. removing A's mapping takes effect */
    if (smmu_xfer_notify(&ev) == -1) die("smmu_xfer_notify re-arm 2");
    if (smmu_mapping_add(obj, SMF_NONE, 0, 1, &ent, 0) < 0) die("smmu_mapping_add remove A");
    memset(a, 0x5A, BUF_LEN);
    ok = edu_dma(EDU_DEV_BUF, pa, 64, 1) == 0;
    for (i = 0; ok && i < 64; i++) ok = a[i] == 0x5A;
    report("unmap-effective", ok, ok ? "A untouched after unmap" : "A written after unmap");
    ok = wait_fault(chid, &st) == 0;
    snprintf(msg, sizeof msg, "fault_addr %#" PRIx64, st.fault_addr);
    report("unmap-reported", ok && (st.fault_addr & ~0xfffull) == pa && is_edu(&st, bdf), msg);

    smmu_obj_destroy(obj);
    smmu_fini();
    pci_device_detach(hdl);
    printf("K0 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
