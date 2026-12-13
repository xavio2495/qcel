/* An IOMMU window for one PCI function through smmuman; see corral.h. */
#include "corral.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>
#include <smmu.h>

#define PULSE_FAULT (_PULSE_CODE_MINAVAIL + 1)
#define PAGE_MASK 0xfffull

struct corral_window {
    struct smmu_object *obj;
    int chid, coid;
    struct sigevent ev;
    pthread_t thr;
    int started;
    pci_bdf_t bdf;
    volatile int attached;
    uint64_t faults, last_addr;      /* updated by the watcher thread, read with atomics */
};

/* Reports every blocked DMA of the attached function. The notification is one-shot and faults are not queued: arm it again first. */
static void *watcher(void *arg)
{
    struct corral_window *w = arg;
    struct _pulse pulse;
    struct smmu_status st;

    for (;;) {
        if (MsgReceivePulse(w->chid, &pulse, sizeof pulse, NULL) == -1 || pulse.code != PULSE_FAULT) continue;
        if (smmu_xfer_notify(&w->ev) == -1) corral_log(SLOG2_ERROR, "window: re-arming the fault notification failed (%d)", errno);
        memset(&st, 0, sizeof st);
        while (smmu_xfer_status(&st) == 1) {
            if (w->attached && st.devid.type == SDT_PCI && st.devid.pci.bus == PCI_BUS(w->bdf) && st.devid.pci.dev == PCI_DEV(w->bdf) &&
                st.devid.pci.func == PCI_FUNC(w->bdf)) {
                __atomic_store_n(&w->last_addr, st.fault_addr, __ATOMIC_RELEASE);
                __atomic_add_fetch(&w->faults, 1, __ATOMIC_RELEASE);
                corral_log(SLOG2_ERROR, "window: DMA blocked at bus address %#llx (flags %#x)", (unsigned long long)st.fault_addr, st.flags);
                if (st.flags & SSF_DROPPED_FAULTS) corral_log(SLOG2_WARNING, "window: further blocked DMAs were dropped by smmuman");
            } else {
                corral_log(SLOG2_WARNING, "window: fault from another device ignored (type %u)", (unsigned)st.devid.type);
            }
            memset(&st, 0, sizeof st);
        }
    }
    return NULL;
}

int corral_window_open(struct corral_window **out)
{
    struct corral_window *w = calloc(1, sizeof *w);
    int rc = -EIO;

    if (!w) return -ENOMEM;
    if (smmu_init(0) < 0) { rc = errno ? -errno : -EIO; corral_log(SLOG2_ERROR, "window: smmu_init failed (%d): is smmuman running?", errno); goto fail; }
    w->obj = smmu_obj_create(SOCF_NONE);
    if (!w->obj) { corral_log(SLOG2_ERROR, "window: smmu_obj_create failed (%d)", errno); goto fail; }
    w->chid = ChannelCreate(_NTO_CHF_PRIVATE);
    w->coid = w->chid == -1 ? -1 : ConnectAttach(0, 0, w->chid, _NTO_SIDE_CHANNEL, 0);
    if (w->chid == -1 || w->coid == -1) goto fail;
    SIGEV_PULSE_INIT(&w->ev, w->coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_FAULT, 0);
    if (MsgRegisterEvent(&w->ev, _NTO_REGEVENT_ALLOW_ANY_SERVER) == -1 || smmu_xfer_notify(&w->ev) == -1) {
        corral_log(SLOG2_ERROR, "window: registering the fault notification failed (%d)", errno);
        goto fail;
    }
    rc = pthread_create(&w->thr, NULL, watcher, w);
    if (rc) { rc = -rc; goto fail; }
    w->started = 1;
    *out = w;
    return 0;
fail:
    corral_window_close(w);
    return rc;
}

int corral_window_map(struct corral_window *w, uint64_t phys, uint64_t len, unsigned dir)
{
    struct smmu_map_entry e;
    uint64_t lo = phys & ~PAGE_MASK, hi;

    if (w->attached || len == 0 || !(dir & (CORRAL_DMA_R | CORRAL_DMA_W))) return -EINVAL;
    if (__builtin_add_overflow(phys, len, &hi) || __builtin_add_overflow(hi, PAGE_MASK, &hi)) return -EINVAL;
    e.phys = lo; e.len = (hi & ~PAGE_MASK) - lo;
    if (smmu_mapping_add(w->obj, (dir & CORRAL_DMA_R ? SMF_READ : 0u) | (dir & CORRAL_DMA_W ? SMF_WRITE : 0u), 0, 1, &e, 0) < 0)
        return errno ? -errno : -EIO;
    return 0;
}

int corral_window_attach(struct corral_window *w, pci_bdf_t bdf)
{
    if (w->attached) return -EBUSY;
    w->bdf = bdf;
    if (smmu_device_add_pci(w->obj, PCI_BUS(bdf), PCI_DEV(bdf), PCI_FUNC(bdf)) < 0) {
        corral_log(SLOG2_ERROR, "window: adding device %x:%x.%x failed (%d): not listed in smmuman's configuration, or no smmu/attach ability",
                   PCI_BUS(bdf), PCI_DEV(bdf), PCI_FUNC(bdf), errno);
        return -EACCES;
    }
    w->attached = 1;
    return 0;
}

uint64_t corral_window_faults(struct corral_window *w, uint64_t *last_addr)
{
    uint64_t n = __atomic_load_n(&w->faults, __ATOMIC_ACQUIRE);
    if (last_addr) *last_addr = __atomic_load_n(&w->last_addr, __ATOMIC_ACQUIRE);
    return n;
}

void corral_window_close(struct corral_window *w)
{
    if (!w) return;
    if (w->started) pthread_cancel(w->thr);
    if (w->obj) smmu_obj_destroy(w->obj);
    free(w);
}
