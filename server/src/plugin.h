#ifndef QCEL_PLUGIN_H
#define QCEL_PLUGIN_H

#include <stdint.h>
#include "../../core/cost.h"
#include "../../core/jobtab.h"
#include "../../lib/include/qcel/qcel.h"

/* Descriptor as the device reads it (little-endian). */
struct qcel_desc {
    uint16_t op;
    uint16_t flags;
    uint32_t job_id;
    uint64_t sg[3];       /* in, wt, out: bus addresses of scatter-gather tables */
    uint32_t len[3];
    uint8_t dims[12];     /* GEMM: 3 x u32; CONV: 6 x u16; RELU: zero */
    uint32_t budget_cycles;
    uint32_t reserved;
};
QCEL_STATIC_ASSERT(desc_size, sizeof(struct qcel_desc) == 64);

#define QCEL_DESC_IRQ_ON_DONE 0x1

/* Completion as the device writes it. */
struct qcel_cqe {
    uint32_t job_id;
    uint16_t status;      /* QCEL_E_* completion status */
    uint16_t reserved;
    uint64_t cycles;
};
QCEL_STATIC_ASSERT(cqe_size, sizeof(struct qcel_cqe) == 16);

enum qcel_knob { QCEL_KNOB_CLK_DIV = 1 };

struct qcel_dev;

/* The only way the server reaches hardware; a second device is a second table. */
struct qcel_dev_ops {
    int (*probe)(struct qcel_dev *);        /* map-time checks, read caps and cost registers */
    int (*init_rings)(struct qcel_dev *);   /* program ring bases and enable the device */
    int (*submit)(struct qcel_dev *, const struct qcel_desc *);
    int (*drain)(struct qcel_dev *, struct qcel_cqe *, int max); /* count, or negative */
    int (*reset)(struct qcel_dev *);
    int (*set_knob)(struct qcel_dev *, enum qcel_knob, uint32_t);
    uint64_t (*estimate_cycles)(const struct qcel_dev *, const qcel_job *);
    uint64_t (*read_cycles)(struct qcel_dev *);  /* device cycle counter */
    int (*inject_fault)(struct qcel_dev *, unsigned kind, uint64_t arg); /* test hook; kinds as QCEL_TEST_HANG.. */
    uint32_t (*cur_job)(struct qcel_dev *);   /* device-side id of the job it is executing, 0 if none; may be NULL */
    int (*faulted)(struct qcel_dev *);        /* non-zero while the device reports a DMA fault; may be NULL */
    int (*read_thermal)(struct qcel_dev *, unsigned *hot, unsigned *temp_mc); /* 0, or -ENOTSUP without a thermal model */
};

struct qcel_dev {
    const struct qcel_dev_ops *ops;
    void *priv;                 /* plugin state */
    volatile uint8_t *bar0;     /* mapped registers; NULL for plugins without any */
    uint32_t bar0_len;
    uint64_t ring_bus, cq_bus;  /* bus addresses of the rings (set by the caller before init_rings) */
    void *ring_va, *cq_va;
    uint32_t ring_size;         /* entries, power of two */
    qcel_cost_params cost;      /* filled by probe */
    unsigned dma_mask_bits;     /* address bits the device can drive; set by probe */
    qcel_jobtab jobs;
    unsigned faults;            /* device misbehaviours seen (bad records, hangs), each followed by a reset */
    unsigned resets;            /* device resets issued */
};

/* Validated front end over the ops. */
int qcel_dev_submit(struct qcel_dev *d, uint32_t ctx, struct qcel_desc *desc, uint32_t *job_id);
/* Drains and checks completions. out and ctxs need room for QCEL_MAX_INFLIGHT entries. If the device
   returns anything inconsistent the device is reset and every job still in flight completes with
   QCEL_E_RESET. Returns the number of records written, or a negative QCEL_E_* code. */
int qcel_dev_drain(struct qcel_dev *d, struct qcel_cqe *out, uint32_t *ctxs);
/* Resets the device and completes every job in flight with QCEL_E_RESET (same output arrays as drain). */
int qcel_dev_reset_fail(struct qcel_dev *d, struct qcel_cqe *out, uint32_t *ctxs);

extern const struct qcel_dev_ops qcel_null_ops;
extern const struct qcel_dev_ops qcel_simnpu_ops;
#ifdef QCEL_RPC_DEV
/* The development plug-in that runs jobs on a host process over an authenticated link; never part of a production build. */
struct qcel_server;
extern const struct qcel_dev_ops qcel_rpc_ops;
int qcel_rpc_dev_attach(struct qcel_dev *d, struct qcel_server *s, const char *ip, unsigned port, const uint8_t key[32]);
#endif
/* Test hook for the null plugin: queue a completion record exactly as given. */
int qcel_null_push(struct qcel_dev *d, const struct qcel_cqe *c);
int qcel_null_dev_init(struct qcel_dev *d, uint32_t ring_size);
void qcel_null_dev_free(struct qcel_dev *d);

#endif
