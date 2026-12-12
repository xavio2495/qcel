#ifndef QCEL_SERVER_H
#define QCEL_SERVER_H

#include <pthread.h>
#include "hw.h"
#include "plugin.h"
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include "../../confine/manifest.h"
#include "../../core/queue.h"
#include "../../core/validator.h"

#define QCEL_MAX_CTX 16
#define QCEL_MAX_JOBS 128
#define QCEL_CTX_MAX_JOBS 32
#define QCEL_CTX_MAX_BUFS 16
#define QCEL_BUF_MAX_BYTES (4u << 20)
#define QCEL_PAGE 4096u
#define QCEL_MAX_EXT 1100        /* extents per imported buffer */
#define QCEL_SG_ENTRIES 512      /* scatter-gather entries per operand table */
#define QCEL_SELFTEST_CTX 0xffffffffu

struct qcel_ext { uint64_t bus; uint32_t len; };
struct qcel_smmu;   /* smmu.c */

/* An imported client buffer: the mapping and the physical extents that back it. */
struct qcel_sbuf {
    void *va;
    size_t len;
    unsigned n_ext, refs;      /* refs: queued or running jobs naming it */
    int ctx_slot;
    struct qcel_ext ext[QCEL_MAX_EXT];
};

/* One per open() of /dev/qcel/N. */
struct qcel_ctxrec {
    uint8_t used, closing, has_event, killed;
    uint32_t id;
    pid_t pid;                 /* client process, for the fault log */
    unsigned nbufs, njobs, running;
    struct sigevent ev;
    rcvid_t ev_rcvid;
};

enum { J_FREE, J_QUEUED, J_RUNNING, J_DONE };

struct qcel_jobrec {
    qcel_qnode node;           /* first, so a queue node casts back to its job */
    uint8_t state, orphan, sg_slot, prio, killed, smmu_mapped;
    int ctx_slot;
    uint64_t id;               /* client-visible, never reused */
    uint16_t op;
    uint32_t buf[3], len[3];
    uint64_t off[3];
    uint32_t dims[6];
    uint64_t est, submit_cycles, start_cycles, cycles, wait_cycles, done_seq;
    uint32_t queue_jumps;
    uint16_t status;
    int has_waiter;
    rcvid_t waiter;
};

struct qcel_server {
    struct qcel_hw hw;
    struct qcel_dev dev;
    qcel_manifest mf;
    struct qcel_dmabuf ring, cq;
    pthread_mutex_t lock;     /* guards dev, counters and the ring */
    pthread_cond_t done;      /* signalled after each drain */
    uint64_t blocking_cycles; /* published blocking term B */
    unsigned next_ctx;
    uint64_t completed, failed; /* completions seen, and those with a non-OK status */

    qcel_bufs bufs;           /* buffer ownership, checked by the core validator */
    struct qcel_sbuf sbuf[QCEL_MAX_BUFS]; /* indexed like bufs */
    struct qcel_ctxrec ctx[QCEL_MAX_CTX];
    struct qcel_jobrec jobs[QCEL_MAX_JOBS];
    qcel_queue queue;
    uint64_t next_job_id, imported_bytes, sg_busy;
    uint32_t next_buf_id, next_ctx_id;
    struct qcel_dmabuf sg;    /* scatter-gather tables, one set per in-flight slot */
    pthread_t dispatcher, watchdog;
    uint64_t done_seq, kills, spurious;
    /* One-shot failure forcing for tests. Each applies to the next job of the context that armed it (slot + 1;
       0 = not armed), so a concurrent honest client's jobs are never hit by someone else's fault. */
    unsigned test_budget_slot1, test_baddesc_slot1, test_fault_slot1;
    unsigned test_fault_running; /* job id + 0 of the injected-fault job while it is on the device */
    uint32_t test_fault_kind;
    uint64_t test_fault_arg;
    pthread_cond_t kick;      /* queue or capacity changed */
    struct qcel_smmu *smmu;   /* NULL when confine = none */
};

#define QCEL_SG_SLOT_BYTES (3u * QCEL_SG_ENTRIES * 16u)

/* jobs.c (QNX only). Calls take s->lock themselves unless noted. */
int qcel_jobs_init(struct qcel_server *s);   /* starts the dispatcher thread */
int qcel_ctx_open(struct qcel_server *s, int *slot);
void qcel_ctx_close(struct qcel_server *s, int slot);
int qcel_buf_import(struct qcel_server *s, int slot, int client_pid, uint64_t handle, uint64_t size, uint32_t flags, uint32_t *buf_id);
int qcel_buf_release(struct qcel_server *s, int slot, uint32_t buf_id);
int qcel_job_submit(struct qcel_server *s, int slot, int prio, const qcel_submit_t *w, uint64_t *job_id, uint64_t *est);
/* 0 and *out filled; -1 when the reply is deferred until the job completes; else an errno */
int qcel_job_wait(struct qcel_server *s, int slot, rcvid_t rcvid, uint64_t job_id, qcel_wait_t *out);
int qcel_job_poll(struct qcel_server *s, int slot, uint64_t job_id, uint32_t *state);
int qcel_job_cancel(struct qcel_server *s, int slot, uint64_t job_id);
int qcel_ctx_set_event(struct qcel_server *s, int slot, rcvid_t rcvid, const struct sigevent *ev);
void qcel_complete_job(struct qcel_server *s, struct qcel_jobrec *j, const struct qcel_cqe *cqe, uint64_t now);
/* Interrupt-thread entry: drains and completes jobs. */
void qcel_on_irq(void *arg, int vector);

/* Stops a context as the confinement layer would on a stray DMA: its queued jobs complete as
   QCEL_E_CTX_KILLED, its running ones report it when they finish, and it can submit nothing more. */
int qcel_ctx_kill(struct qcel_server *s, int slot);
void qcel_stats_fill(struct qcel_server *s, qcel_stats_t *out);
#ifdef QCEL_TEST_HOOKS
int qcel_test_hook(struct qcel_server *s, int slot, uint32_t kind, uint64_t arg);
#endif

/* Confinement hooks (smmu.c). Called with the lock held; all are no-ops when the window is off. */
int qcel_hook_map(struct qcel_server *s, const struct qcel_sbuf *b);      /* import: open-contexts maps the buffer */
void qcel_hook_unmap(struct qcel_server *s, const struct qcel_sbuf *b);   /* release */
int qcel_hook_job_map(struct qcel_server *s, struct qcel_jobrec *j);      /* strict: before the device sees the job */
void qcel_hook_job_unmap(struct qcel_server *s, struct qcel_jobrec *j);   /* strict: when the job is done with */

/* smmu.c: the IOMMU window (X4), fault handling (X5) and its self-test. Direction bits for map: */
#define QCEL_DMA_R 1u
#define QCEL_DMA_W 2u
int qcel_smmu_start(struct qcel_server *s);        /* map rings and tables, then add the device; starts the fault thread */
int qcel_smmu_selftest(struct qcel_server *s);     /* proves confinement before clients are accepted */
int qcel_smmu_map(struct qcel_server *s, uint64_t bus, uint64_t len, unsigned dir);
int qcel_smmu_unmap(struct qcel_server *s, uint64_t bus, uint64_t len);
void qcel_smmu_counts(struct qcel_server *s, uint64_t *maps, uint64_t *unmaps, uint64_t *faults);
/* A job completed (lock held). dma_error: the device reported a DMA error for a job that really ran. Completions and
   IOMMU faults are paired (core/pairing.h): a context dies only when one of each match. ctx_id 0 is the server's probe. */
void qcel_smmu_completion(struct qcel_server *s, uint64_t ctx_id, uint64_t job_id, int dma_error);
#ifdef QCEL_TEST_HOOKS
void qcel_smmu_fake_fault(struct qcel_server *s, uint64_t addr);   /* lock held */
#endif

/* jobs.c helpers for smmu.c */
int qcel_ctx_kill_locked(struct qcel_server *s, int slot);
void qcel_fail_all(struct qcel_server *s);
void qcel_ctx_set_pid(struct qcel_server *s, int slot, pid_t pid);

size_t qcel_simnpu_priv_size(void);
void qcel_simnpu_state(struct qcel_dev *d, char *buf, size_t n);

/* resmgr.c: attaches /dev/qcel/N and serves clients; returns only on error. */
int qcel_resmgr_run(struct qcel_server *s, const char *path);

#endif
