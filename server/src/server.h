#ifndef QCEL_SERVER_H
#define QCEL_SERVER_H

#include <pthread.h>
#include <time.h>
#include "hw.h"
#include "plugin.h"
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include "../../confine/manifest.h"
#include "../../core/queue.h"
#include "../../core/validator.h"
#include "../../core/modes_core.h"
#include "../../modes/modefile.h"

#define QCEL_MAX_CTX 16
#define QCEL_MAX_JOBS 128
#define QCEL_CTX_MAX_JOBS 32
#define QCEL_CTX_MAX_BUFS 16
#define QCEL_BUF_MAX_BYTES (4u << 20)
/* One process may not take every slot of a shared table: its contexts, imported buffers and jobs are capped as a sum over its contexts, and
   one subscription slot is kept back for the controller. */
#define QCEL_PID_MAX_CTX 4
#define QCEL_PID_MAX_BUFS 32
#define QCEL_PID_MAX_JOBS 64
#define QCEL_SUBS_RESERVED 1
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
    uint8_t used, closing, has_event, killed, controller, ident_ok;
    char type_name[48];       /* the client's security type, "" when there is no policy */
    uint32_t type_id, uid;
    qcel_ctx_id_t id;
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
    uint64_t eligible_ns;      /* earliest time the dispatcher may feed it (batch window) */
    uint64_t est, submit_cycles, start_cycles, cycles, wait_cycles, done_seq;
    uint32_t queue_jumps;
    uint16_t status;
    int has_waiter;
    rcvid_t waiter;
};

#define QCEL_MAX_PROFILES QCEL_MD_MAX_PROFILES   /* the signed set may hold this many: one limit for both */
#define QCEL_MAX_SUBS 16

/* A condition variable whose timed waits run on the monotonic clock: a step of the wall clock must not lengthen or end a wait. */
static inline void qcel_cond_init_mono(pthread_cond_t *c)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}

struct qcel_contract_rec { uint8_t used; int ctx_slot; uint32_t id; qcel_contract_def c; };
struct qcel_prof { uint8_t used; char type[48]; uint32_t mask; uint64_t max_job_cycles, batch_ns; char pool[96], variant[32], mode[32]; };
struct qcel_sub { uint8_t used; int ctx_slot; uint32_t kind; struct sigevent ev; rcvid_t rcvid; };

struct qcel_server {
    struct corral_hw hw;
    struct qcel_dev dev;
    qcel_manifest mf;
    struct corral_dmabuf ring, cq;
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
    uint32_t next_buf_id;
    qcel_ctx_id_t next_ctx_id;
    struct corral_dmabuf sg;    /* scatter-gather tables, one set per in-flight slot */
    /* accelerator modes */
    qcel_cfg cfg, pending_cfg;   /* in force; waiting for a job boundary */
    int has_pending, cfg_rc;
    uint32_t generation;
    qcel_env env;
    struct qcel_contract_rec contracts[QCEL_MAX_CONTRACTS];
    uint32_t next_contract_id;
    struct qcel_prof profiles[QCEL_MAX_PROFILES];
    struct qcel_sub subs[QCEL_MAX_SUBS];
    unsigned thermal_hot, thermal_temp_mc, thermal_gen, thermal_seen;
    uint32_t alog_seq;           /* sequence number of the structured admission log */
    void *secpol;                /* policy handle for naming client types, NULL without a policy */
    pthread_cond_t cfgdone;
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
int qcel_ctx_open(struct qcel_server *s, pid_t pid, int *slot);
void qcel_ctx_close(struct qcel_server *s, int slot);
int qcel_buf_import(struct qcel_server *s, int slot, int client_pid, uint64_t handle, uint64_t size, uint32_t flags, uint32_t *buf_id);
int qcel_buf_release(struct qcel_server *s, int slot, uint32_t buf_id);
int qcel_job_submit(struct qcel_server *s, int slot, int prio, const qcel_submit_t *w, uint64_t *job_id, uint64_t *est);
/* 0 and *out filled; -1 when the reply is deferred until the job completes; else an errno */
int qcel_job_wait(struct qcel_server *s, int slot, rcvid_t rcvid, uint64_t job_id, qcel_wait_t *out);
int qcel_job_poll(struct qcel_server *s, int slot, uint64_t job_id, uint32_t *state);
int qcel_job_cancel(struct qcel_server *s, int slot, uint64_t job_id);
int qcel_job_unblock(struct qcel_server *s, int slot, rcvid_t rcvid);   /* takes the lock */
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

/* modes.c (QNX only). Lock held unless noted. */
void qcel_modes_init(struct qcel_server *s);                        /* before the dispatcher starts */
void qcel_ctx_identity(struct qcel_server *s, int slot, uint32_t type_id, uint32_t uid);  /* takes the lock */
void qcel_cfg_fill_locked(struct qcel_server *s, qcel_config_t *out);
uint64_t qcel_eff_max_job(struct qcel_server *s, int ctx_slot);      /* the cap that applies to this client */
uint64_t qcel_eff_batch_ns(struct qcel_server *s, int ctx_slot);
int qcel_cfg_request(struct qcel_server *s, const qcel_cfg *want, qcel_config_t *now); /* takes the lock; blocks until applied */
void qcel_cfg_fill(struct qcel_server *s, qcel_config_t *out);       /* takes the lock */
void qcel_cfg_apply_pending(struct qcel_server *s);                  /* dispatcher: device idle */
int qcel_admit_cfg(struct qcel_server *s, const qcel_cfg *c, qcel_admit_t *out);       /* takes the lock */
int qcel_contract_op(struct qcel_server *s, int slot, int prio, qcel_contract_t *c);   /* takes the lock */
void qcel_contracts_drop_ctx(struct qcel_server *s, int slot);
int qcel_shed_best_effort(struct qcel_server *s, uint32_t *count);   /* takes the lock (jobs.c) */
int qcel_at_risk_raise(struct qcel_server *s, const char *text);     /* takes the lock */
int qcel_subscribe_op(struct qcel_server *s, int slot, rcvid_t rcvid, uint32_t kind, const void *ev64);
void qcel_subs_drop_ctx(struct qcel_server *s, int slot);
void qcel_thermal_event(struct qcel_server *s);                      /* THERMAL interrupt */
void qcel_thermal_fill(struct qcel_server *s, qcel_thermal_t *out);  /* takes the lock */
int qcel_profile_set_op(struct qcel_server *s, const qcel_profile_t *p);               /* takes the lock */
void qcel_profile_clear_op(struct qcel_server *s);                                     /* takes the lock */
uint64_t qcel_now_ns(void);
void qcel_alog(struct qcel_server *s, const char *fmt, ...) __attribute__((format(printf, 2, 3))); /* lock held (or single-threaded start-up) */
void qcel_alog_text(const char *in, char *out, size_t cap);          /* printable ASCII, no double quote */
void qcel_deliver_kind(struct qcel_server *s, uint32_t kind);        /* pulse to every subscriber of this kind */
void qcel_shed_job(struct qcel_server *s, struct qcel_jobrec *j);    /* queued job -> QCEL_E_SHED (jobs.c) */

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
/* A job completed (lock held). dma_error: the device reported a DMA error for a job that really ran. Completions and
   IOMMU faults are paired (core/pairing.h): a context dies only when one of each match. ctx_id 0 is the server's probe. */
void qcel_smmu_completion(struct qcel_server *s, uint64_t ctx_id, uint64_t job_id, int dma_error);
#ifdef QCEL_TEST_HOOKS
void qcel_smmu_fake_fault(struct qcel_server *s, uint64_t addr);   /* lock held */
#endif

/* jobs.c helpers for smmu.c */
int qcel_ctx_kill_locked(struct qcel_server *s, int slot);
void qcel_fail_all(struct qcel_server *s);

size_t qcel_simnpu_priv_size(void);
void qcel_simnpu_state(struct qcel_dev *d, char *buf, size_t n);

/* resmgr.c: attaches /dev/qcel/N and serves clients; returns only on error. */
int qcel_resmgr_run(struct qcel_server *s, const char *path);

#endif
