#include "server.h"
#include "../../core/errmap.h"
#include "../../core/sched.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/slog2.h>
#ifdef QCEL_RPC_DEV
#include "../../rpcdev/link.h"
#endif

#define RING_ENTRIES 64u
#define SIMNPU_VID 0x1234
#define SIMNPU_DID 0x11f0

static const char default_manifest[] =
    "[device]\npci = \"1234:11f0\"\nbars = [0]\nirq = \"msi:0-2\"\npath = \"/dev/qcel/0\"\n"
    "[dma]\npool = \"/memory/below4G\"\nwindow = \"4M\"\nconfine = \"open-contexts\"\n"
    "[accel]\nmax_job_cycles = 2_000_000\nqueue_depth = 4\nist_priority = 200\n"
    "[security]\nsecpol_type = \"qcel_drv_t\"\n";

static struct qcel_server S;

#ifdef QCEL_RPC_DEV
/* the development plug-in: no PCI function, no interrupts, no IOMMU window; jobs go to a host process */
static char rpc_ip[64], rpc_keyfile[256];
static unsigned rpc_port;
static int rpc_on;
#endif

/* The PCI function, its registers and the plug-in for it. */
static int open_device(struct qcel_server *s)
{
    unsigned vid, did, bus, dev, fn, dom;
    pci_bdf_t bdf = PCI_BDF_NONE;
    int rc;

    if (strlen(s->mf.pci) == 9 && sscanf(s->mf.pci, "%4x:%4x", &vid, &did) == 2) {
        qcel_log(SLOG2_INFO, "pci: selector %s picks the first matching instance only", s->mf.pci);
    } else if (sscanf(s->mf.pci, "%4x:%2x:%2x.%1x", &dom, &bus, &dev, &fn) == 4 && dom == 0) {
        bdf = PCI_BDF(bus, dev, fn);
        vid = SIMNPU_VID; did = SIMNPU_DID; /* checked against the device below */
    } else {
        qcel_log(SLOG2_ERROR, "manifest: pci selector %s is not supported (segment 0 only)", s->mf.pci);
        return -EINVAL;
    }
    rc = corral_pci_open(&s->hw, bdf, (uint16_t)vid, (uint16_t)did, 0, 4);
    if (rc) return rc;
    s->dev.ops = &qcel_simnpu_ops;
    s->dev.priv = calloc(1, qcel_simnpu_priv_size());
    if (!s->dev.priv) return -ENOMEM;
    s->dev.bar0 = s->hw.bar0; s->dev.bar0_len = s->hw.bar0_len;
    s->dev.ring_size = RING_ENTRIES;
    rc = s->dev.ops->probe(&s->dev);
    if (rc) qcel_log(SLOG2_ERROR, "probe failed (%d)", rc);
    return rc;
}

#ifdef QCEL_RPC_DEV
static int open_rpc_device(struct qcel_server *s)
{
    uint8_t key[32];
    int rc = rpc_key_load(rpc_keyfile, key);
    if (rc) { qcel_log(SLOG2_ERROR, "rpc-accel: key file %s: %s", rpc_keyfile, strerror(-rc)); return rc; }
    s->mf.confine_none = 1; s->mf.strict = 0;      /* nothing here does DMA: there is no window to open */
    rc = qcel_rpc_dev_attach(&s->dev, s, rpc_ip, rpc_port, key);
    memset(key, 0, sizeof key);
    if (rc) return rc;
    s->dev.ring_size = RING_ENTRIES;
    return s->dev.ops->probe(&s->dev);
}
#endif

static int load_manifest(const char *path, qcel_manifest *m)
{
    static char buf[QCEL_MF_MAX_FILE + 1];
    size_t n;
    unsigned line;
    int rc;
    if (!path) {
        rc = qcel_manifest_parse(default_manifest, sizeof default_manifest - 1, m, &line);
    } else {
        FILE *f = fopen(path, "rb");
        if (!f) return -errno;
        n = fread(buf, 1, sizeof buf, f);
        fclose(f);
        rc = qcel_manifest_parse(buf, n, m, &line);
    }
    if (rc) qcel_log(SLOG2_ERROR, "manifest: error %d at line %u", rc, line);
    return rc;
}

static int bring_up(struct qcel_server *s, const char *manifest)
{
    uint64_t b;
    int rc;

    memset(s, 0, sizeof *s);
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->done, NULL);
    rc = load_manifest(manifest, &s->mf);
    if (rc) return rc;
    if (!s->mf.has_accel) { qcel_log(SLOG2_ERROR, "manifest has no accel section"); return -EINVAL; }
#ifdef QCEL_RPC_DEV
    rc = rpc_on ? open_rpc_device(s) : open_device(s);
#else
    rc = open_device(s);
#endif
    if (rc) return rc;

    rc = corral_dma_alloc(s->mf.dma_pool, RING_ENTRIES * 64u, s->dev.dma_mask_bits, &s->ring);
    if (!rc) rc = corral_dma_alloc(s->mf.dma_pool, RING_ENTRIES * 16u, s->dev.dma_mask_bits, &s->cq);
    if (rc) { qcel_log(SLOG2_ERROR, "ring allocation failed (%d)", rc); return rc; }
    s->dev.ring_va = s->ring.va; s->dev.ring_bus = s->ring.bus;
    s->dev.cq_va = s->cq.va; s->dev.cq_bus = s->cq.bus;
    /* strict confinement opens only the running job's buffers, so the device runs one job at a time */
    qcel_jobtab_init(&s->dev.jobs, s->mf.strict ? 1 : (s->mf.queue_depth < RING_ENTRIES ? s->mf.queue_depth : RING_ENTRIES - 1));
    rc = corral_dma_alloc(s->mf.dma_pool, (size_t)s->dev.jobs.limit * QCEL_SG_SLOT_BYTES, s->dev.dma_mask_bits, &s->sg);
    if (rc) { qcel_log(SLOG2_ERROR, "scatter-gather memory allocation failed (%d)", rc); return rc; }
    /* the window goes up before anything can start the device (see smmu.c) */
    rc = qcel_smmu_start(s);
    if (rc) { qcel_log(SLOG2_ERROR, "IOMMU window failed (%d): refusing to start; set confine = \"none\" to run unconfined", rc); return rc; }
    qcel_modes_init(s);
    rc = qcel_jobs_init(s);
    if (rc) { qcel_log(SLOG2_ERROR, "dispatcher start failed (%d)", rc); return rc; }
    rc = s->dev.ops->init_rings(&s->dev);
    if (rc) { qcel_log(SLOG2_ERROR, "init_rings failed (%d)", rc); return rc; }

    rc = qcel_blocking_term(s->mf.max_job_cycles, s->dev.cost.job_overhead, s->dev.jobs.limit, &b);
    if (rc) { qcel_log(SLOG2_ERROR, "blocking term: %s", strerror(qcel_err_to_errno(rc))); return -EINVAL; }
    s->blocking_cycles = b;
    qcel_log(SLOG2_INFO, "start: ring %u entries, queue depth %u, max job %llu cycles, blocking term %llu cycles, confine %s",
             RING_ENTRIES, s->dev.jobs.limit, (unsigned long long)s->mf.max_job_cycles,
             (unsigned long long)b, s->mf.confine_none ? "none" : s->mf.strict ? "strict" : "open-contexts");
    qcel_log(SLOG2_INFO, "start: cost macs/cycle %u dma bytes/cycle %u overhead %u sram %u refetch %u; limits tensor %llu dim %u macs %llu",
             s->dev.cost.macs_per_cycle, s->dev.cost.dma_bytes_per_cycle, s->dev.cost.job_overhead,
             s->dev.cost.sram_bytes, s->dev.cost.refetch_factor, (unsigned long long)s->dev.cost.max_tensor_bytes,
             s->dev.cost.max_dim, (unsigned long long)s->dev.cost.max_macs);
    return 0;
}

/* Starts one interrupt thread per MSI vector the manifest names. */
static int start_irqs(struct qcel_server *s)
{
    int i, rc;
#ifdef QCEL_RPC_DEV
    if (rpc_on) return 0;      /* the plug-in has its own notifier */
#endif
    for (i = 0; i < (int)s->mf.irq_count && i < s->hw.nvec; i++) {
        rc = corral_irq_start(s->hw.irq[s->mf.irq_first + i], i, (int)s->mf.ist_priority, qcel_on_irq, s);
        if (rc) return rc;
    }
    return 0;
}

/* Submits n small RELU jobs through the whole path and waits until every one has completed. */
static int selftest(struct qcel_server *s, unsigned n)
{
    struct corral_dmabuf data, sg;
    struct qcel_desc d;
    unsigned submitted = 0;
    uint8_t *e;
    uint32_t id;
    int rc;

    rc = corral_dma_alloc(s->mf.dma_pool, 4096, s->dev.dma_mask_bits, &data);
    if (!rc) rc = corral_dma_alloc(s->mf.dma_pool, 4096, s->dev.dma_mask_bits, &sg);
    if (rc) return rc;
    if (qcel_smmu_map(s, data.bus, 4096, QCEL_DMA_R | QCEL_DMA_W) || qcel_smmu_map(s, sg.bus, 4096, QCEL_DMA_R)) return -EIO;
    /* sg table 0 (in) and 1 (out): one entry each covering 64 bytes of data */
    e = sg.va;
    for (unsigned t = 0; t < 2; t++) {
        uint64_t a = data.bus + 256u * t; uint32_t len = 64, fl = 1;
        memcpy(e + t * 16, &a, 8); memcpy(e + t * 16 + 8, &len, 4); memcpy(e + t * 16 + 12, &fl, 4);
    }
    memset(&d, 0, sizeof d);
    d.op = QCEL_OP_RELU_INT8; d.flags = QCEL_DESC_IRQ_ON_DONE;
    d.sg[0] = sg.bus; d.sg[2] = sg.bus + 16; d.len[0] = 64; d.len[2] = 64;
    pthread_mutex_lock(&s->lock);
    while (s->completed < n) {
        while (submitted < n && (rc = qcel_dev_submit(&s->dev, QCEL_SELFTEST_CTX, &d, &id)) == 0) submitted++;
        if (rc != 0 && rc != QCEL_E_NOSPC) { pthread_mutex_unlock(&s->lock); return -EIO; }
        {   /* bounded wait: a stalled device fails the test instead of hanging it */
            struct timespec ts;
            char st[160];
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 5;
            if (pthread_cond_timedwait(&s->done, &s->lock, &ts) == ETIMEDOUT) {
                qcel_simnpu_state(&s->dev, st, sizeof st);
                qcel_log(SLOG2_ERROR, "selftest stalled: %llu of %u completed; %s", (unsigned long long)s->completed, n, st);
                break;
            }
        }
        if (s->dev.faults) break;
    }
    qcel_log(SLOG2_INFO, "selftest: %u jobs submitted, %llu completed, %llu with an error status, %u device faults",
             submitted, (unsigned long long)s->completed, (unsigned long long)s->failed, s->dev.faults);
    printf("SELFTEST %s submitted=%u completed=%llu failed=%llu faults=%u\n",
           (s->completed == n && !s->failed && !s->dev.faults) ? "PASS" : "FAIL",
           submitted, (unsigned long long)s->completed, (unsigned long long)s->failed, s->dev.faults);
    rc = (s->completed == n && !s->failed && !s->dev.faults) ? 0 : 1;
    pthread_mutex_unlock(&s->lock);
    return rc;
}

int main(int argc, char **argv)
{
    const char *manifest = NULL;
    unsigned selftest_jobs = 0;
    int i, rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--selftest") && i + 1 < argc) selftest_jobs = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--manifest") && i + 1 < argc) manifest = argv[++i];
#ifdef QCEL_RPC_DEV
        else if (!strcmp(argv[i], "--rpc") && i + 1 < argc) {
            if (sscanf(argv[++i], "%63[0-9.]:%u", rpc_ip, &rpc_port) != 2 || rpc_port == 0 || rpc_port > 65535) { fprintf(stderr, "qcel-server: --rpc wants IPV4:PORT\n"); return 2; }
            rpc_on = 1;
        }
        else if (!strcmp(argv[i], "--rpc-key") && i + 1 < argc) snprintf(rpc_keyfile, sizeof rpc_keyfile, "%s", argv[++i]);
#endif
        else { fprintf(stderr, "usage: qcel-server [--manifest file] [--selftest jobs]\n"); return 2; }
    }
#ifdef QCEL_RPC_DEV
    if (rpc_on && (!rpc_keyfile[0] || selftest_jobs)) { fprintf(stderr, "qcel-server: --rpc needs --rpc-key FILE and has no --selftest\n"); return 2; }
#endif
    qcel_log_init();
    rc = bring_up(&S, manifest);
    if (rc) return 1;
    rc = start_irqs(&S);
    if (rc) { qcel_log(SLOG2_ERROR, "irq start failed (%d)", rc); return 1; }
    rc = qcel_smmu_selftest(&S);
    if (rc) { qcel_log(SLOG2_ERROR, "confinement self-test failed (%d): refusing to accept clients", rc); return 1; }
    if (selftest_jobs) return selftest(&S, selftest_jobs);
    rc = qcel_resmgr_run(&S, S.mf.path);
    qcel_log(SLOG2_ERROR, "resmgr stopped (%d)", rc);
    return 1;
}
