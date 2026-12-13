/*
 * The IOMMU window around the device (X4), the transgression path (X5) and strict mapping (X8).
 *
 * One smmuman object holds everything the device may touch: the rings, completion queue and scatter-gather
 * tables for the server's whole life, plus client buffers either from import to release (open-contexts) or
 * only while a job that names them is on the device (strict). Mappings are identity (bus address = physical).
 * One PCI function is one requester ID, so this separates the device from the rest of memory, never one
 * client's buffer from another's while both are mapped.
 *
 * The rule from the K0 test: map first, then add the device. A device added to an object with no mappings
 * is left in pass-through even though the call succeeds.
 */
#include "server.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>
#include <smmu.h>
#include "../../core/pairing.h"

#define PULSE_FAULT (_PULSE_CODE_MINAVAIL + 1)
#define PAGE_MASK ((uint64_t)QCEL_PAGE - 1)
#define MAX_RNG (3u * QCEL_SG_ENTRIES + 8u)
#define PROBE_WAIT_S 5
#define DEV_FAULT_DMA_OOB 3u   /* the device's own fault kind: write 64 bytes at the given bus address */

struct rng { uint64_t lo, hi; unsigned dir; };   /* [lo, hi), page aligned */

struct qcel_smmu {
    struct smmu_object *obj;
    int chid, coid;
    struct sigevent ev;
    pthread_t thr;
    uint64_t maps, unmaps, faults;
    qcel_pairing pair;                       /* faults waiting for the job that caused them, and DMA-error completions waiting for a fault */
    uint64_t unattributed, ambiguous;
    struct rng rg[MAX_RNG];                  /* scratch for one job's ranges; guarded by s->lock */
    struct smmu_map_entry ent[MAX_RNG];
};

static unsigned smf(unsigned dir) { return (dir & QCEL_DMA_R ? SMF_READ : 0u) | (dir & QCEL_DMA_W ? SMF_WRITE : 0u); }

static int sm_apply(struct qcel_server *s, unsigned flags, const struct smmu_map_entry *e, unsigned n)
{
    if (n == 0) return 0;
    if (smmu_mapping_add(s->smmu->obj, flags, 0, n, e, 0) < 0) return errno ? errno : EIO;
    if (flags == SMF_NONE) s->smmu->unmaps += n; else s->smmu->maps += n;
    return 0;
}

int qcel_smmu_map(struct qcel_server *s, uint64_t bus, uint64_t len, unsigned dir)
{
    struct smmu_map_entry e;
    uint64_t lo = bus & ~PAGE_MASK, hi;
    if (!s->smmu) return 0;
    if (len == 0 || __builtin_add_overflow(bus, len, &hi) || __builtin_add_overflow(hi, PAGE_MASK, &hi)) return EINVAL;
    hi &= ~PAGE_MASK;
    e.phys = lo; e.len = hi - lo;
    return sm_apply(s, smf(dir), &e, 1);
}

int qcel_smmu_unmap(struct qcel_server *s, uint64_t bus, uint64_t len)
{
    struct smmu_map_entry e;
    uint64_t lo = bus & ~PAGE_MASK, hi;
    if (!s->smmu) return 0;
    if (len == 0 || __builtin_add_overflow(bus, len, &hi) || __builtin_add_overflow(hi, PAGE_MASK, &hi)) return EINVAL;
    hi &= ~PAGE_MASK;
    e.phys = lo; e.len = hi - lo;
    return sm_apply(s, SMF_NONE, &e, 1);
}

void qcel_smmu_counts(struct qcel_server *s, uint64_t *maps, uint64_t *unmaps, uint64_t *faults)
{
    *maps = s->smmu ? s->smmu->maps : 0;
    *unmaps = s->smmu ? s->smmu->unmaps : 0;
    *faults = s->smmu ? s->smmu->faults : 0;
}

/* ---- open-contexts: the whole buffer for its whole life ---- */

static int buf_entries(struct qcel_server *s, const struct qcel_sbuf *b)
{
    unsigned i;
    for (i = 0; i < b->n_ext; i++) {
        uint64_t lo = b->ext[i].bus & ~PAGE_MASK, hi;
        if (__builtin_add_overflow(b->ext[i].bus, (uint64_t)b->ext[i].len, &hi)) return EINVAL;
        hi = (hi + PAGE_MASK) & ~PAGE_MASK;
        s->smmu->ent[i].phys = lo;
        s->smmu->ent[i].len = hi - lo;
    }
    return 0;
}

int qcel_hook_map(struct qcel_server *s, const struct qcel_sbuf *b)
{
    int rc;
    if (!s->smmu || s->mf.strict) return 0;   /* strict maps per job instead */
    if ((rc = buf_entries(s, b)) != 0) return rc;
    return sm_apply(s, SMF_READ | SMF_WRITE, s->smmu->ent, b->n_ext);
}

void qcel_hook_unmap(struct qcel_server *s, const struct qcel_sbuf *b)
{
    if (!s->smmu || s->mf.strict) return;
    if (buf_entries(s, b) == 0) (void)sm_apply(s, SMF_NONE, s->smmu->ent, b->n_ext);
}

/* ---- strict: a job's operands, only while it runs ---- */

static int cmp_rng(const void *a, const void *b)
{
    const struct rng *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : 0;
}

/* The pages each operand covers, direction-limited (inputs read, the output written), overlaps merged
   with their directions combined. Leaves the result in smmu->rg and returns the count, or -errno. */
static int job_ranges(struct qcel_server *s, const struct qcel_jobrec *j)
{
    struct rng *r = s->smmu->rg;
    unsigned i, e, n = 0, m = 0;

    for (i = 0; i < 3; i++) {
        const struct qcel_sbuf *b;
        uint64_t pos = 0, off = j->off[i], len = j->len[i];
        int bs;
        if (j->op == QCEL_OP_RELU_INT8 && i == 1) continue;
        bs = qcel_bufs_slot(&s->bufs, j->buf[i]);
        if (bs < 0) return -EINVAL;
        b = &s->sbuf[bs];
        for (e = 0; e < b->n_ext && len; e++) {
            uint64_t end = pos + b->ext[e].len, lo, hi;
            if (end > off) {
                lo = off > pos ? off : pos;
                hi = off + len < end ? off + len : end;
                if (hi > lo) {
                    uint64_t a = b->ext[e].bus + (lo - pos), z = a + (hi - lo);
                    if (n == MAX_RNG) return -E2BIG;
                    r[n].lo = a & ~PAGE_MASK;
                    r[n].hi = (z + PAGE_MASK) & ~PAGE_MASK;
                    r[n].dir = i == 2 ? QCEL_DMA_W : QCEL_DMA_R;
                    n++;
                    len -= hi - lo; off = hi;
                }
            }
            pos = end;
        }
        if (len) return -EINVAL;
    }
    qsort(r, n, sizeof r[0], cmp_rng);
    for (i = 0; i < n; i++) {
        if (m && r[i].lo < r[m - 1].hi) {          /* overlap: widen and combine the directions */
            if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi;
            r[m - 1].dir |= r[i].dir;
        } else {
            r[m++] = r[i];
        }
    }
    return (int)m;
}

static int apply_job_ranges(struct qcel_server *s, int n, int add)
{
    unsigned dir, k;
    int rc = 0;
    for (dir = 1; dir <= 3; dir++) {
        unsigned c = 0;
        for (k = 0; k < (unsigned)n; k++) {
            if (s->smmu->rg[k].dir != dir) continue;
            s->smmu->ent[c].phys = s->smmu->rg[k].lo;
            s->smmu->ent[c].len = s->smmu->rg[k].hi - s->smmu->rg[k].lo;
            c++;
        }
        if (!c) continue;
        rc = sm_apply(s, add ? smf(dir) : SMF_NONE, s->smmu->ent, c);
        if (rc && add) {                           /* leave nothing half open */
            unsigned back;
            for (back = 1; back < dir; back++) {
                unsigned q = 0;
                for (k = 0; k < (unsigned)n; k++)
                    if (s->smmu->rg[k].dir == back) { s->smmu->ent[q].phys = s->smmu->rg[k].lo; s->smmu->ent[q].len = s->smmu->rg[k].hi - s->smmu->rg[k].lo; q++; }
                (void)sm_apply(s, SMF_NONE, s->smmu->ent, q);
            }
            return rc;
        }
    }
    return rc;
}

int qcel_hook_job_map(struct qcel_server *s, struct qcel_jobrec *j)
{
    int n, rc;
    if (!s->smmu || !s->mf.strict) return 0;
    n = job_ranges(s, j);
    if (n < 0) return -n;
    if ((rc = apply_job_ranges(s, n, 1)) != 0) return rc;
    j->smmu_mapped = 1;
    return 0;
}

void qcel_hook_job_unmap(struct qcel_server *s, struct qcel_jobrec *j)
{
    int n;
    if (!j->smmu_mapped) return;
    j->smmu_mapped = 0;
    n = job_ranges(s, j);
    if (n >= 0) (void)apply_job_ranges(s, n, 0);
}

/* ---- X5: a transgression becomes a killed context ---- */

/* A fault is blamed on a context only when it pairs with a DMA-error completion of one of that context's jobs (see
   core/pairing.h). The device's own idea of the running job is not used: by the time a fault is handled it may have
   moved on to someone else's job. Anything unpaired or ambiguous is logged and counted, and kills nobody. */
/* How long a fault waits for the job that caused it. 200 ms, like the 16-event window in core/pairing.h, is a judgment
   call, not a measurement: long enough for the completion interrupt to be handled, short enough that a stale fault
   cannot meet a later job's evidence.
   Known limit, on the safe side: QEMU's intel-iommu records one fault until it is acknowledged ("compression of
   faults"), so two DMA-error jobs close together can yield one fault. The second job's E_DMA then has no partner and
   its context is spared that time. Sparing a rogue once costs nothing (the IOMMU already blocked the write); killing
   an honest client does. */
#define PAIR_MAX_AGE_NS (200ull * 1000000ull)

static uint64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void act(struct qcel_server *s, const qcel_pair_verdict *v, unsigned n)
{
    unsigned k, i;

    for (k = 0; k < n; k++) {
        switch (v[k].kind) {
        case QCEL_PAIR_KILL: {
            int slot = -1;
            for (i = 0; i < QCEL_MAX_CTX; i++)
                if (s->ctx[i].used && s->ctx[i].id == v[k].ctx_id) slot = (int)i;
            if (slot < 0) {
                qcel_log(SLOG2_INFO, "smmu: DMA fault addr %#llx paired with context %llu, which has already gone",
                         (unsigned long long)v[k].addr, (unsigned long long)v[k].ctx_id);
            } else {
                struct qcel_ctxrec *c = &s->ctx[slot];
                int running = 0, rc;
                for (i = 0; i < QCEL_MAX_JOBS; i++)
                    if (s->jobs[i].state == J_RUNNING && s->jobs[i].ctx_slot == slot) running = 1;
                qcel_log(SLOG2_ERROR, "smmu: DMA fault addr %#llx flags %#x paired with the DMA error of job %llu: context %llu pid %d",
                         (unsigned long long)v[k].addr, v[k].flags, (unsigned long long)v[k].job_id,
                         (unsigned long long)c->id, (int)c->pid);
                rc = qcel_ctx_kill_locked(s, slot);
                qcel_log(SLOG2_ERROR, "smmu: context %llu %s", (unsigned long long)v[k].ctx_id, rc == 0 ? "killed" : "was already dead");
                /* still on the device after a fault it should have stopped: do not trust it, start it clean */
                if (running && s->dev.ops->faulted && s->dev.ops->faulted(&s->dev)) {
                    qcel_log(SLOG2_ERROR, "smmu: device still reports a fault with the job running, resetting it");
                    qcel_fail_all(s);
                }
            }
            break; }
        case QCEL_PAIR_PROBE:
            qcel_log(SLOG2_INFO, "smmu: DMA fault addr %#llx flags %#x during the server's own probe", (unsigned long long)v[k].addr, v[k].flags);
            break;
        case QCEL_PAIR_UNATTRIBUTED:
            s->smmu->unattributed++;
            qcel_log(SLOG2_ERROR, "smmu: unattributed DMA fault at %#llx: no job reported a DMA error for it, nobody killed",
                     (unsigned long long)v[k].addr);
            break;
        case QCEL_PAIR_AMBIGUOUS:
            s->smmu->ambiguous++;
            qcel_log(SLOG2_ERROR, "smmu: ambiguous DMA fault at %#llx: more than one context reported a DMA error, nobody killed",
                     (unsigned long long)v[k].addr);
            break;
        }
    }
}

void qcel_smmu_completion(struct qcel_server *s, uint64_t ctx_id, uint64_t job_id, int dma_error)
{
    qcel_pair_verdict v[8];
    if (!s->smmu) return;
    act(s, v, qcel_pair_completion(&s->smmu->pair, ctx_id, job_id, dma_error, mono_ns(), v, 8));
}

static void handle_fault(struct qcel_server *s, const struct smmu_status *st)
{
    qcel_pair_verdict v[8];

    if (st->devid.type != SDT_PCI || st->devid.pci.bus != PCI_BUS(s->hw.bdf) ||
        st->devid.pci.dev != PCI_DEV(s->hw.bdf) || st->devid.pci.func != PCI_FUNC(s->hw.bdf)) {
        qcel_log(SLOG2_WARNING, "smmu: fault from another device ignored (type %u)", (unsigned)st->devid.type);
        return;
    }
    s->smmu->faults++;
    act(s, v, qcel_pair_fault(&s->smmu->pair, st->fault_addr, st->flags, mono_ns(), v, 8));
    if (st->flags & SSF_DROPPED_FAULTS) qcel_log(SLOG2_WARNING, "smmu: further faults were dropped by smmuman");
}

#ifdef QCEL_TEST_HOOKS
void qcel_smmu_fake_fault(struct qcel_server *s, uint64_t addr)
{
    qcel_pair_verdict v[8];
    if (!s->smmu) return;
    s->smmu->faults++;
    act(s, v, qcel_pair_fault(&s->smmu->pair, addr, 0, mono_ns(), v, 8));
}
#endif

static void *fault_thread(void *arg)
{
    struct qcel_server *s = arg;
    struct _pulse pulse;
    struct smmu_status st;

    for (;;) {
        if (qcel_pair_pending(&s->smmu->pair)) {     /* a fault is waiting for its job: give it a bounded time */
            uint64_t ns = PAIR_MAX_AGE_NS;
            TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
        }
        if (MsgReceivePulse(s->smmu->chid, &pulse, sizeof pulse, NULL) == -1) {
            if (errno == ETIMEDOUT) {
                qcel_pair_verdict v[8];
                pthread_mutex_lock(&s->lock);
                act(s, v, qcel_pair_expire(&s->smmu->pair, mono_ns(), PAIR_MAX_AGE_NS, v, 8));
                pthread_mutex_unlock(&s->lock);
            }
            continue;
        }
        if (pulse.code != PULSE_FAULT) continue;
        /* the notification is one-shot and faults are not queued: arm again before reading */
        if (smmu_xfer_notify(&s->smmu->ev) == -1) qcel_log(SLOG2_ERROR, "smmu: re-arming the fault notification failed (%d)", errno);
        pthread_mutex_lock(&s->lock);
        memset(&st, 0, sizeof st);
        while (smmu_xfer_status(&st) == 1) {
            handle_fault(s, &st);
            memset(&st, 0, sizeof st);
        }
        pthread_cond_broadcast(&s->done);
        pthread_cond_signal(&s->kick);
        pthread_mutex_unlock(&s->lock);
    }
    return NULL;
}

/* ---- start-up ---- */

int qcel_smmu_start(struct qcel_server *s)
{
    struct qcel_smmu *m;
    struct smmu_map_entry e;
    pthread_attr_t at;
    struct sched_param sp;
    int rc;

    if (s->mf.confine_none) {
        qcel_log(SLOG2_ERROR, "smmu: confine = none: the device's DMA is NOT confined; any memory is reachable by it");
        return 0;
    }
    m = calloc(1, sizeof *m);
    if (!m) return -ENOMEM;
    if (smmu_init(0) < 0) { rc = -errno; qcel_log(SLOG2_ERROR, "smmu: smmu_init failed (%d): is smmuman running?", errno); free(m); return rc ? rc : -EIO; }
    m->obj = smmu_obj_create(SOCF_NONE);
    if (!m->obj) { qcel_log(SLOG2_ERROR, "smmu: smmu_obj_create failed (%d)", errno); free(m); return -EIO; }
    s->smmu = m;

    /* mappings first, then the device (see the file comment) */
    e.phys = s->ring.bus & ~PAGE_MASK; e.len = (s->ring.len + PAGE_MASK) & ~PAGE_MASK;
    rc = sm_apply(s, SMF_READ, &e, 1);
    e.phys = s->cq.bus & ~PAGE_MASK; e.len = (s->cq.len + PAGE_MASK) & ~PAGE_MASK;
    if (!rc) rc = sm_apply(s, SMF_WRITE, &e, 1);
    e.phys = s->sg.bus & ~PAGE_MASK; e.len = (s->sg.len + PAGE_MASK) & ~PAGE_MASK;
    if (!rc) rc = sm_apply(s, SMF_READ, &e, 1);
    if (rc) { qcel_log(SLOG2_ERROR, "smmu: mapping the rings failed (%d)", rc); return -rc; }
    if (smmu_device_add_pci(m->obj, PCI_BUS(s->hw.bdf), PCI_DEV(s->hw.bdf), PCI_FUNC(s->hw.bdf)) < 0) {
        qcel_log(SLOG2_ERROR, "smmu: adding device %x:%x.%x failed (%d): not listed in smmuman's configuration, or no smmu/attach ability",
                 PCI_BUS(s->hw.bdf), PCI_DEV(s->hw.bdf), PCI_FUNC(s->hw.bdf), errno);
        return -EACCES;
    }

    m->chid = ChannelCreate(_NTO_CHF_PRIVATE);
    m->coid = m->chid == -1 ? -1 : ConnectAttach(0, 0, m->chid, _NTO_SIDE_CHANNEL, 0);
    if (m->chid == -1 || m->coid == -1) return -EIO;
    SIGEV_PULSE_INIT(&m->ev, m->coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_FAULT, 0);
    if (MsgRegisterEvent(&m->ev, _NTO_REGEVENT_ALLOW_ANY_SERVER) == -1 || smmu_xfer_notify(&m->ev) == -1) {
        qcel_log(SLOG2_ERROR, "smmu: registering the fault notification failed (%d)", errno);
        return -EIO;
    }
    pthread_attr_init(&at);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_FIFO);
    sp.sched_priority = s->mf.has_accel && s->mf.ist_priority > 1 ? (int)s->mf.ist_priority - 1 : 10; /* below the interrupt threads */
    pthread_attr_setschedparam(&at, &sp);
    rc = pthread_create(&m->thr, &at, fault_thread, s);
    pthread_attr_destroy(&at);
    if (rc) return -rc;
    qcel_log(SLOG2_INFO, "smmu: device %x:%x.%x confined to rings %llu B, completion queue %llu B, tables %llu B; clients' buffers: %s",
             PCI_BUS(s->hw.bdf), PCI_DEV(s->hw.bdf), PCI_FUNC(s->hw.bdf), (unsigned long long)s->ring.len,
             (unsigned long long)s->cq.len, (unsigned long long)s->sg.len,
             s->mf.strict ? "only while a job runs (strict)" : "from import to release (open-contexts)");
    return 0;
}

/* Waits for pred under s->lock, up to PROBE_WAIT_S seconds. */
static int wait_until(struct qcel_server *s, uint64_t *counter, uint64_t target)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += PROBE_WAIT_S;
    while (*counter < target)
        if (pthread_cond_timedwait(&s->done, &s->lock, &ts) == ETIMEDOUT) return -1;
    return 0;
}

static int probe_job(struct qcel_server *s, const struct corral_dmabuf *sg, uint64_t *ok)
{
    struct qcel_desc d;
    uint64_t want = s->completed + 1, failed0 = s->failed;
    uint32_t id;
    memset(&d, 0, sizeof d);
    d.op = QCEL_OP_RELU_INT8; d.flags = QCEL_DESC_IRQ_ON_DONE;
    d.sg[0] = sg->bus; d.sg[2] = sg->bus + 16; d.len[0] = 64; d.len[2] = 64;
    if (qcel_dev_submit(&s->dev, QCEL_SELFTEST_CTX, &d, &id) != 0) return -1;
    if (wait_until(s, &s->completed, want) != 0) return -1;
    *ok = s->failed == failed0;
    return 0;
}

/* Proves, before any client is accepted, that the window does what this file says: a job over mapped
   memory completes; where the device model supports fault injection, a stray write to unmapped memory is
   blocked and reported. */
int qcel_smmu_selftest(struct qcel_server *s)
{
    struct corral_dmabuf data, sg, victim;
    uint8_t *e;
    uint64_t c0, f0, ok = 0, faults0 = 0;
    unsigned t, i;
    int rc, bad = 0, injected;

    if (!s->smmu) return 0;
    rc = corral_dma_alloc(s->mf.dma_pool, 4096, s->dev.dma_mask_bits, &data);
    if (!rc) rc = corral_dma_alloc(s->mf.dma_pool, 4096, s->dev.dma_mask_bits, &sg);
    if (!rc) rc = corral_dma_alloc(s->mf.dma_pool, 4096, s->dev.dma_mask_bits, &victim);
    if (rc) return rc;
    memset(victim.va, 0xA5, 4096);
    e = sg.va;
    for (t = 0; t < 2; t++) {
        uint64_t a = data.bus + 256u * t; uint32_t len = 64, fl = 1;
        memcpy(e + t * 16, &a, 8); memcpy(e + t * 16 + 8, &len, 4); memcpy(e + t * 16 + 12, &fl, 4);
    }
    if (qcel_smmu_map(s, data.bus, 4096, QCEL_DMA_R | QCEL_DMA_W) || qcel_smmu_map(s, sg.bus, 4096, QCEL_DMA_R)) return -EIO;

    pthread_mutex_lock(&s->lock);
    c0 = s->completed; f0 = s->failed;
    if (probe_job(s, &sg, &ok) != 0 || !ok) {
        qcel_log(SLOG2_ERROR, "smmu self-test: a job over mapped memory did not complete cleanly");
        bad = 1;
    }
    injected = !bad && s->dev.ops->inject_fault && s->dev.ops->inject_fault(&s->dev, DEV_FAULT_DMA_OOB, victim.bus) == 0;
    if (injected) {
        faults0 = s->smmu->faults;
        if (probe_job(s, &sg, &ok) != 0) bad = 1;
        else if (wait_until(s, &s->smmu->faults, faults0 + 1) != 0) {
            qcel_log(SLOG2_ERROR, "smmu self-test: a write to unmapped memory was not reported");
            bad = 1;
        }
        for (i = 0; i < 4096; i++) if (((uint8_t *)victim.va)[i] != 0xA5) { bad = 1; break; }
        if (bad) qcel_log(SLOG2_ERROR, "smmu self-test: unmapped memory was written by the device or the write was not blocked");
    } else if (!bad) {
        qcel_log(SLOG2_WARNING, "smmu self-test: the device cannot inject faults, so blocked DMA was not verified");
    }
    s->completed = c0; s->failed = f0;   /* the probe jobs are not the clients' */
    pthread_mutex_unlock(&s->lock);
    (void)qcel_smmu_unmap(s, data.bus, 4096);
    (void)qcel_smmu_unmap(s, sg.bus, 4096);
    qcel_log(bad ? SLOG2_ERROR : SLOG2_INFO, "smmu self-test: %s%s", bad ? "FAILED" : "passed", injected && !bad ? " (stray write blocked and reported)" : "");
    return bad ? -EIO : 0;
}
