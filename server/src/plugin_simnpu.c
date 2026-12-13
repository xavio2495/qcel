#include "plugin.h"
#include "hw.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The only file that knows simnpu's register map. Every register read is untrusted. */
enum { R_ID = 0x000, R_CAPS = 0x008, R_CTRL = 0x010, R_STATUS = 0x014, R_RING_LO = 0x020, R_RING_HI = 0x024,
       R_RING_SIZE = 0x028, R_DOORBELL = 0x02c, R_HEAD = 0x030, R_CQ_LO = 0x034, R_CQ_HI = 0x038,
       R_CQ_TAIL = 0x03c, R_IRQ_STATUS = 0x040, R_IRQ_MASK = 0x044, R_IRQ_ACK = 0x048,
       R_CYCLES_LO = 0x050, R_CYCLES_HI = 0x054, R_CLK_DIV = 0x060, R_COST_MACS = 0x080, R_COST_DMA = 0x084, R_COST_OVH = 0x088, R_SRAM = 0x08c,
       R_COST_REFETCH = 0x090, R_MAX_TENSOR = 0x094, R_MAX_DIM = 0x098, R_MAX_MACS_LO = 0x0a0, R_MAX_MACS_HI = 0x0a4 };
#define SNPU_MAGIC 0x53504e55u
#define CTRL_ENABLE 1u
#define CTRL_RESET 2u
#define ST_RESETTING 16u
#define IRQ_ALL 7u
#define DESC_BYTES 64u
#define CQE_BYTES 16u
#define MAX_RING 256u
#define RESET_POLLS 100000

struct snpu { unsigned tail, cq_read; };

static uint32_t rd(const struct qcel_dev *d, unsigned off) { return *(volatile uint32_t *)(d->bar0 + off); }
static void wr(struct qcel_dev *d, unsigned off, uint32_t v) { *(volatile uint32_t *)(d->bar0 + off) = v; }

static int s_probe(struct qcel_dev *d)
{
    uint32_t caps;
    if (!d->bar0 || d->bar0_len < 0x100) return -EINVAL;
    if (rd(d, R_ID) != SNPU_MAGIC) return -ENODEV;
    caps = rd(d, R_CAPS);
    d->dma_mask_bits = 64;
    d->cost.macs_per_cycle = rd(d, R_COST_MACS);
    d->cost.dma_bytes_per_cycle = rd(d, R_COST_DMA);
    d->cost.job_overhead = rd(d, R_COST_OVH);
    d->cost.sram_bytes = rd(d, R_SRAM);
    d->cost.refetch_factor = rd(d, R_COST_REFETCH);
    /* limits: older builds return 0 for registers they lack, which means unknown */
    d->cost.max_tensor_bytes = rd(d, R_MAX_TENSOR);
    d->cost.max_dim = rd(d, R_MAX_DIM);
    d->cost.max_macs = (uint64_t)rd(d, R_MAX_MACS_LO) | (uint64_t)rd(d, R_MAX_MACS_HI) << 32;
    if (!d->cost.macs_per_cycle || !d->cost.dma_bytes_per_cycle) return -EIO; /* estimates would be meaningless */
    {   /* the device states its largest ring in CAPS[31:16]; ours must not exceed it */
        uint32_t maxr = caps >> 16;
        if (maxr < 2 || maxr > MAX_RING) return -EIO;
        if (d->ring_size == 0 || d->ring_size > maxr || (d->ring_size & (d->ring_size - 1))) return -EINVAL;
    }
    return 0;
}

/* Puts the device in its power-on state: a restarted server may find it mid-job. */
static int hw_reset(struct qcel_dev *d)
{
    int i;
    wr(d, R_CTRL, CTRL_RESET);
    for (i = 0; i < RESET_POLLS && (rd(d, R_STATUS) & ST_RESETTING); i++) ;
    return (rd(d, R_STATUS) & ST_RESETTING) ? -EIO : 0;
}

static int s_init_rings(struct qcel_dev *d)
{
    struct snpu *p = d->priv;
    if (!d->ring_va || !d->cq_va || (d->ring_bus & 63u) || (d->cq_bus & 15u)) return -EINVAL;
    if (hw_reset(d)) return -EIO;
    wr(d, R_CTRL, 0);
    wr(d, R_RING_LO, (uint32_t)d->ring_bus);
    wr(d, R_RING_HI, (uint32_t)(d->ring_bus >> 32));
    wr(d, R_RING_SIZE, d->ring_size);
    wr(d, R_CQ_LO, (uint32_t)d->cq_bus);
    wr(d, R_CQ_HI, (uint32_t)(d->cq_bus >> 32));
    wr(d, R_IRQ_MASK, 0); /* a set bit masks that cause; all causes enabled */
    wr(d, R_CTRL, CTRL_ENABLE);
    p->tail = p->cq_read = 0;
    return 0;
}

static int s_submit(struct qcel_dev *d, const struct qcel_desc *desc)
{
    struct snpu *p = d->priv;
    uint8_t *slot;
    uint32_t head = rd(d, R_HEAD);
    if (head >= d->ring_size) return -EIO; /* device state is nonsense */
    /* one slot stays free so tail never catches up with head */
    if (((p->tail + 1) & (d->ring_size - 1)) == head) return -EBUSY;
    slot = (uint8_t *)d->ring_va + (size_t)p->tail * DESC_BYTES;
    memcpy(slot, desc, DESC_BYTES);
    p->tail = (p->tail + 1) & (d->ring_size - 1);
    wr(d, R_DOORBELL, p->tail);
    return 0;
}

static int s_drain(struct qcel_dev *d, struct qcel_cqe *out, int max)
{
    struct snpu *p = d->priv;
    uint32_t tail, n;
    int k = 0;
    /* ack first, then read the tail: a completion landing after the ack raises a fresh interrupt, one
       landing before it is already visible in the tail */
    wr(d, R_IRQ_ACK, IRQ_ALL);
    tail = rd(d, R_CQ_TAIL);
    if (tail >= d->ring_size) return -1;
    n = (tail - p->cq_read) & (d->ring_size - 1);
    if (n > (uint32_t)max) return -1; /* more than we could have outstanding */
    while (n--) {
        memcpy(&out[k], (uint8_t *)d->cq_va + (size_t)p->cq_read * CQE_BYTES, CQE_BYTES);
        p->cq_read = (p->cq_read + 1) & (d->ring_size - 1);
        k++;
    }
    return k;
}

static int s_reset(struct qcel_dev *d)
{
    memset(d->cq_va, 0, (size_t)d->ring_size * CQE_BYTES);
    return s_init_rings(d); /* resets the hardware first */
}

static int s_knob(struct qcel_dev *d, enum qcel_knob k, uint32_t v)
{
    if (k != QCEL_KNOB_CLK_DIV || v < 1 || v > 8) return -EINVAL;
    wr(d, R_CLK_DIV, v);
    return 0;
}

static uint64_t s_est(const struct qcel_dev *d, const qcel_job *j) { return qcel_estimate_cycles(&d->cost, j); }

static uint64_t s_cycles(struct qcel_dev *d)
{
    uint32_t hi, lo, hi2;
    hi = rd(d, R_CYCLES_HI);
    do { hi2 = hi; lo = rd(d, R_CYCLES_LO); hi = rd(d, R_CYCLES_HI); } while (hi != hi2);
    return (uint64_t)hi << 32 | lo;
}

enum { R_FI = 0x100, R_FI_ARG_LO = 0x104, R_FI_ARG_HI = 0x108 };

/* Arms a one-shot device fault (needs the device model's fault-inject switch). Kinds 1..4 are the device's own. */
static int s_inject(struct qcel_dev *d, unsigned kind, uint64_t arg)
{
    if (!(rd(d, R_CAPS) & 8u)) return -ENOTSUP;
    if (kind < 1 || kind > 4) return -EINVAL;
    wr(d, R_FI_ARG_LO, (uint32_t)arg);
    wr(d, R_FI_ARG_HI, (uint32_t)(arg >> 32));
    wr(d, R_FI, kind);
    return 0;
}

/* CUR_JOB_ID is whatever the device says; the caller only uses it to look a job up in its own table. */
static uint32_t s_cur_job(struct qcel_dev *d) { return rd(d, 0x058); }
static int s_faulted(struct qcel_dev *d) { return (rd(d, R_STATUS) & 8u) != 0; }

/* The thermal model is present only with the device's thermal switch; STATUS.HOT is its hysteresis output. */
static int s_thermal(struct qcel_dev *d, unsigned *hot, unsigned *temp_mc)
{
    if (!(rd(d, R_CAPS) & 16u)) return -ENOTSUP;
    /* TEMP first: reading it brings the model up to now, and STATUS.HOT must be read after that to agree with it */
    *temp_mc = rd(d, 0x064);
    *hot = (rd(d, R_STATUS) & 64u) != 0;
    return 0;
}

const struct qcel_dev_ops qcel_simnpu_ops = { s_probe, s_init_rings, s_submit, s_drain, s_reset, s_knob, s_est, s_cycles, s_inject, s_cur_job, s_faulted, s_thermal };

size_t qcel_simnpu_priv_size(void) { return sizeof(struct snpu); }

/* One line of device state for the log when something stalls. */
void qcel_simnpu_state(struct qcel_dev *d, char *buf, size_t n)
{
    snprintf(buf, n, "status %#x ctrl %#x head %u cq_tail %u irq_status %#x irq_mask %#x",
             rd(d, R_STATUS), rd(d, R_CTRL), rd(d, R_HEAD), rd(d, R_CQ_TAIL), rd(d, R_IRQ_STATUS), rd(d, R_IRQ_MASK));
}
