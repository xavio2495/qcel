/*
 * qcel client ABI, version 1.2 (FROZEN).
 *
 * Nothing in this file changes meaning from here on: structs only ever grow at the end (a new minor adds
 * fields after the old ones and the server answers older, shorter structs), commands are never renumbered
 * or reused, and field offsets are fixed. tests/host/test_abi_frozen.c pins every size, offset and command
 * number to literal constants, and tests/target/m6_abi0.c runs a client built against the 1.0 layout.
 * A change that breaks either is an ABI break and needs a new major version.
 */
#ifndef QCEL_QCEL_H
#define QCEL_QCEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QCEL_ABI_MAJOR 1
#define QCEL_ABI_MINOR 2

/* Compile-time check usable in C99. */
#define QCEL_STATIC_ASSERT(name, cond) typedef char qcel_assert_##name[(cond) ? 1 : -1]

/* Completion status (u16 in the completion record). */
enum {
    QCEL_E_OK = 0,
    QCEL_E_BADDESC = 1,
    QCEL_E_DMA = 2,
    QCEL_E_BUDGET = 3,
    QCEL_E_RESET = 4,
    QCEL_E_CTX_KILLED = 5,
    QCEL_E_SHED = 6              /* queued work dropped by the controller (mode change or at-risk shedding) */
};

enum { QCEL_OP_GEMM_INT8 = 1, QCEL_OP_CONV_INT8 = 2, QCEL_OP_RELU_INT8 = 3 };

/* Every request and reply struct starts with this, so fields can be appended. */
typedef struct {
    uint16_t abi_major;
    uint16_t abi_minor;
    uint32_t size; /* sizeof the whole struct as the sender knows it */
} qcel_hdr;
QCEL_STATIC_ASSERT(hdr_size, sizeof(qcel_hdr) == 8);

typedef struct {
    qcel_hdr hdr;
    uint16_t driver_major, driver_minor;
    uint32_t server_pid;          /* the pid to name in shm_create_handle() */
} qcel_version_t;

typedef struct {
    qcel_hdr hdr;
    uint32_t ops;                 /* bit (op - 1) set when supported */
    uint32_t queue_depth;
    uint64_t max_job_cycles;
    uint64_t blocking_cycles;     /* B */
    uint64_t blocking_model_ns;   /* B in model time */
    uint32_t macs_per_cycle;
    uint32_t dma_bytes_per_cycle;
    uint32_t job_overhead;
    uint32_t sram_bytes;
    uint32_t refetch_factor;
    uint32_t confine_mode;        /* 0 none, 1 strict */
    /* appended in ABI 1.1 */
    uint32_t abi_features;        /* bit0 stats; bit1 test hooks compiled in */
    uint32_t reserved1;
} qcel_caps_t;

typedef struct {
    qcel_hdr hdr;
    uint64_t shm_handle;          /* in: from shm_create_handle() naming the server */
    uint64_t size;                /* in: bytes, a multiple of the page size */
    uint32_t flags;               /* in: zero */
    uint32_t buf_id;              /* out */
} qcel_import_t;

typedef struct {
    qcel_hdr hdr;
    uint32_t buf_id;
    uint32_t reserved;
} qcel_release_t;

typedef struct {
    uint32_t buf_id;
    uint32_t len;
    uint64_t off;
} qcel_wire_ref;
QCEL_STATIC_ASSERT(ref_size, sizeof(qcel_wire_ref) == 16);

typedef struct {
    qcel_hdr hdr;
    uint16_t op;                  /* in */
    uint16_t flags;               /* in */
    uint32_t reserved0;
    qcel_wire_ref in, wt, out;    /* in */
    uint32_t dims[6];             /* in; see the validator for the rules */
    uint64_t job_id;              /* out */
    uint64_t est_cycles;          /* out */
} qcel_submit_t;

typedef struct {
    qcel_hdr hdr;
    uint64_t job_id;              /* in */
    uint64_t timeout_ns;          /* in; must be 0: bound the wait with TimerTimeout instead */
    uint16_t status;              /* out: QCEL_E_* completion status */
    uint16_t reserved0;
    uint32_t reserved1;
    uint64_t cycles;              /* out: device cycles the job ran */
    uint64_t wait_cycles;         /* out: device cycles from accept to completion */
    /* appended in ABI 1.1 */
    uint64_t done_seq;            /* out: completion order across all clients, from 1 */
    uint32_t queue_jumps;         /* out: earlier-submitted jobs still queued when this one was dispatched */
    uint32_t reserved2;
} qcel_wait_t;

enum { QCEL_JOB_UNKNOWN = 0, QCEL_JOB_QUEUED = 1, QCEL_JOB_RUNNING = 2, QCEL_JOB_DONE = 3 };

typedef struct {
    qcel_hdr hdr;
    uint64_t job_id;              /* in */
    uint32_t state;               /* out: 0 unknown, 1 queued, 2 running, 3 done */
    uint32_t reserved;
} qcel_poll_t;

typedef struct {
    qcel_hdr hdr;
    uint64_t job_id;
} qcel_cancel_t;

#define QCEL_STATS_PRIOS 8
/* Counts only. Added in ABI 1.1. */
typedef struct {
    qcel_hdr hdr;
    uint32_t contexts, buffers;
    uint32_t queued, running;
    uint64_t jobs_done, jobs_failed, faults, resets, kills;
    uint32_t n_prio;
    uint32_t irqs_spurious;      /* interrupts that found nothing to drain */
    struct { uint32_t prio, count; } queued_by_prio[QCEL_STATS_PRIOS]; /* priorities with queued jobs, highest first */
} qcel_stats_t;

/* ---- ABI 1.2 additions: accelerator modes (additive; everything above is unchanged) ---- */

/* The accelerator configuration a mode selects. */
typedef struct {
    uint32_t clk_div;           /* 1..8 */
    uint32_t queue_depth;       /* jobs the device holds at once; at most the manifest's queue_depth */
    uint64_t max_job_cycles;    /* at most the manifest's max_job_cycles */
    uint64_t batch_window_ns;   /* a job may be held this long before it is fed to the device */
} qcel_cfg;

typedef struct {
    qcel_hdr hdr;
    qcel_cfg cfg;               /* in force (SET: the request; reply: what is now in force) */
    uint64_t blocking_cycles;   /* published blocking term B for it, in device cycles */
    uint64_t blocking_model_ns; /* the same in model time, batch window included */
    uint32_t generation;        /* counts applied configurations */
    uint32_t pending;           /* a request is waiting for a job boundary */
} qcel_config_t;

typedef struct {
    qcel_hdr hdr;
    qcel_cfg cfg;               /* candidate */
    int32_t result;             /* 0 admitted; EBUSY refused */
    int32_t contract;           /* index of the contract named in `why`, or -1 */
    char why[96];
} qcel_admit_t;

typedef struct {
    qcel_hdr hdr;
    uint64_t period_ns, deadline_ns, wcet_cycles; /* deadline <= period; wcet at clk_div 1 */
    char name[24];
    uint32_t contract_id;       /* out */
    uint32_t flags;             /* bit0: drop contract_id instead of registering */
    int32_t result;             /* out: 0 registered; EBUSY refused under the configuration in force */
    int32_t reserved;
    char why[96];               /* out: reason on refusal */
} qcel_contract_t;

typedef struct { qcel_hdr hdr; uint32_t count; uint32_t reserved; } qcel_shed_t;
typedef struct { qcel_hdr hdr; char text[96]; } qcel_atrisk_t;

enum { QCEL_SUB_THERMAL = 1, QCEL_SUB_AT_RISK = 2, QCEL_SUB_CONFIG = 3 };
typedef struct {
    qcel_hdr hdr;
    uint32_t kind, reserved;
    uint8_t ev[64];             /* a struct sigevent registered with MsgRegisterEvent(ev, fd) */
} qcel_subscribe_t;

typedef struct { qcel_hdr hdr; uint32_t available, hot, temp_mc, generation; } qcel_thermal_t;

/* Per-client-type overrides, pushed by the controller: applied to clients whose security type is `type`. */
enum { QCEL_PROF_MAX_JOB = 1, QCEL_PROF_BATCH = 2, QCEL_PROF_POOL = 4, QCEL_PROF_VARIANT = 8 };
typedef struct {
    qcel_hdr hdr;
    char type[48];
    uint32_t present_mask, reserved;
    uint64_t max_job_cycles, batch_window_ns;
    char dma_pool[96];
    char variant[32];
    char mode[32];
} qcel_profile_t;

#ifdef QCEL_TEST_HOOKS
/* Fault injection and failure forcing for the test suite; compiled into the server only with -DQCEL_TEST_HOOKS. */
enum {
    QCEL_TEST_HANG = 1,       /* the next job the device starts never completes */
    QCEL_TEST_BAD_CQE = 2,    /* the next job's completion record is garbage */
    QCEL_TEST_DMA_OOB = 3,    /* the next job also writes 64 bytes at bus address `arg` */
    QCEL_TEST_IRQ_STORM = 4,  /* the next job's completion is followed by spurious interrupts */
    QCEL_TEST_BUDGET_ONE = 100, /* the next job is dispatched with a device budget of 1 cycle */
    QCEL_TEST_BAD_DESC = 101, /* the next job is dispatched with a corrupted descriptor */
    QCEL_TEST_KILL_SELF = 102, /* kills the calling context as the confinement layer would */
    QCEL_TEST_FAKE_FAULT = 103, /* the IOMMU fault path sees a fault at `arg` that no job caused */
    QCEL_TEST_ATTR_UNLOCK_CHECK = 105, /* answers EIO if the framework's unlock of the attribute lock ever failed since the server started, else 0 */
    QCEL_TEST_IMPORT_HOLD = 104 /* arg N: the next IMPORT of N bytes stops after it has reserved its share and before it maps anything; arg 0 lets it go; arg ~0 answers 0
                                 when one is stopped and EAGAIN when not */
};
typedef struct {
    qcel_hdr hdr;
    uint32_t kind;
    uint32_t reserved;
    uint64_t arg;
} qcel_test_t;
#endif

QCEL_STATIC_ASSERT(version_size, sizeof(qcel_version_t) == 16);
QCEL_STATIC_ASSERT(caps_size, sizeof(qcel_caps_t) == 72);
QCEL_STATIC_ASSERT(import_size, sizeof(qcel_import_t) == 32);
QCEL_STATIC_ASSERT(release_size, sizeof(qcel_release_t) == 16);
QCEL_STATIC_ASSERT(submit_size, sizeof(qcel_submit_t) == 104);
QCEL_STATIC_ASSERT(wait_size, sizeof(qcel_wait_t) == 64);
QCEL_STATIC_ASSERT(poll_size, sizeof(qcel_poll_t) == 24);
QCEL_STATIC_ASSERT(import_off, offsetof(qcel_import_t, buf_id) == 28);
QCEL_STATIC_ASSERT(stats_size, sizeof(qcel_stats_t) == 136);
QCEL_STATIC_ASSERT(stats_fits, sizeof(qcel_stats_t) < 16384);
QCEL_STATIC_ASSERT(cfg_size, sizeof(qcel_cfg) == 24);
QCEL_STATIC_ASSERT(config_size, sizeof(qcel_config_t) == 56);
QCEL_STATIC_ASSERT(admit_size, sizeof(qcel_admit_t) == 136);
QCEL_STATIC_ASSERT(contract_size, sizeof(qcel_contract_t) == 168);
QCEL_STATIC_ASSERT(shed_size, sizeof(qcel_shed_t) == 16);
QCEL_STATIC_ASSERT(atrisk_size, sizeof(qcel_atrisk_t) == 104);
QCEL_STATIC_ASSERT(subscribe_size, sizeof(qcel_subscribe_t) == 80);
QCEL_STATIC_ASSERT(thermal_size, sizeof(qcel_thermal_t) == 24);
QCEL_STATIC_ASSERT(profile_size, sizeof(qcel_profile_t) == 240);
QCEL_STATIC_ASSERT(cancel_size, sizeof(qcel_cancel_t) == 16);
QCEL_STATIC_ASSERT(submit_dims_off, offsetof(qcel_submit_t, dims) == 64);
QCEL_STATIC_ASSERT(submit_job_off, offsetof(qcel_submit_t, job_id) == 88);

/* devctl numbers: class 0x05 (the miscellaneous class), commands 0xC0..0xCF.
   Encoding: (size << 16) | (class << 8) | cmd | direction in the top two bits
   (to driver 0x80000000, from driver 0x40000000). The size field is 14 bits. */
#define QCEL_DCMD_CLASS 0x05
#ifdef __QNX__
#include <devctl.h>
#include <sys/siginfo.h>
#define QCEL_DIO_IN(cmd, t)    __DIOT(QCEL_DCMD_CLASS, cmd, t)
#define QCEL_DIO_OUT(cmd, t)   __DIOF(QCEL_DCMD_CLASS, cmd, t)
#define QCEL_DIO_INOUT(cmd, t) __DIOTF(QCEL_DCMD_CLASS, cmd, t)
#else
#define QCEL_DIO_BASE(cmd, t) (((uint32_t)sizeof(t) << 16) | ((uint32_t)QCEL_DCMD_CLASS << 8) | (cmd))
#define QCEL_DIO_IN(cmd, t)    (QCEL_DIO_BASE(cmd, t) | 0x80000000u)
#define QCEL_DIO_OUT(cmd, t)   (QCEL_DIO_BASE(cmd, t) | 0x40000000u)
#define QCEL_DIO_INOUT(cmd, t) (QCEL_DIO_BASE(cmd, t) | 0xC0000000u)
#endif

/* Payloads must fit the 14-bit size field. */
QCEL_STATIC_ASSERT(version_fits, sizeof(qcel_version_t) < 16384);
QCEL_STATIC_ASSERT(caps_fits, sizeof(qcel_caps_t) < 16384);
QCEL_STATIC_ASSERT(import_fits, sizeof(qcel_import_t) < 16384);
QCEL_STATIC_ASSERT(release_fits, sizeof(qcel_release_t) < 16384);
QCEL_STATIC_ASSERT(submit_fits, sizeof(qcel_submit_t) < 16384);
QCEL_STATIC_ASSERT(wait_fits, sizeof(qcel_wait_t) < 16384);
QCEL_STATIC_ASSERT(poll_fits, sizeof(qcel_poll_t) < 16384);
QCEL_STATIC_ASSERT(cancel_fits, sizeof(qcel_cancel_t) < 16384);

#define DCMD_QCEL_VERSION QCEL_DIO_OUT(0xC0, qcel_version_t)
#define DCMD_QCEL_CAPS    QCEL_DIO_OUT(0xC1, qcel_caps_t)
#define DCMD_QCEL_IMPORT  QCEL_DIO_INOUT(0xC2, qcel_import_t)
#define DCMD_QCEL_RELEASE QCEL_DIO_IN(0xC3, qcel_release_t)
#define DCMD_QCEL_SUBMIT  QCEL_DIO_INOUT(0xC4, qcel_submit_t)
#define DCMD_QCEL_WAIT    QCEL_DIO_INOUT(0xC5, qcel_wait_t)
#define DCMD_QCEL_POLL    QCEL_DIO_INOUT(0xC6, qcel_poll_t)
#define DCMD_QCEL_CANCEL  QCEL_DIO_IN(0xC7, qcel_cancel_t)
#define DCMD_QCEL_STATS   QCEL_DIO_OUT(0xC9, qcel_stats_t)
/* ABI 1.2: modes */
#define DCMD_QCEL_CONFIG_GET QCEL_DIO_OUT(0xCA, qcel_config_t)
#define DCMD_QCEL_CONFIG_SET QCEL_DIO_INOUT(0xCB, qcel_config_t)       /* controller only */
#define DCMD_QCEL_ADMIT      QCEL_DIO_INOUT(0xCC, qcel_admit_t)        /* controller only */
#define DCMD_QCEL_CONTRACT   QCEL_DIO_INOUT(0xCD, qcel_contract_t)
#define DCMD_QCEL_SHED       QCEL_DIO_INOUT(0xCE, qcel_shed_t)         /* controller only */
#define DCMD_QCEL_AT_RISK    QCEL_DIO_IN(0xD0, qcel_atrisk_t)          /* controller only */
#define DCMD_QCEL_SUBSCRIBE  QCEL_DIO_IN(0xD1, qcel_subscribe_t)       /* THERMAL: controller only */
#define DCMD_QCEL_THERMAL_GET QCEL_DIO_OUT(0xD2, qcel_thermal_t)
#define DCMD_QCEL_PROFILE_SET QCEL_DIO_IN(0xD3, qcel_profile_t)        /* controller only */
#define DCMD_QCEL_PROFILE_CLEAR QCEL_DIO_IN(0xD4, qcel_hdr)            /* controller only */
#ifdef QCEL_TEST_HOOKS
#define DCMD_QCEL_TEST    QCEL_DIO_IN(0xCF, qcel_test_t)
#endif

#ifdef __QNX__
/* Payload is the client's struct sigevent, registered with MsgRegisterEvent. */
#define QCEL_EVENT_T struct sigevent
#else
typedef struct { unsigned char opaque[64]; } qcel_sigevent_host; /* stands in for struct sigevent off QNX */
#define QCEL_EVENT_T qcel_sigevent_host
#endif
#define DCMD_QCEL_SET_EVENT QCEL_DIO_IN(0xC8, QCEL_EVENT_T)

#ifdef __QNX__
#include <sys/siginfo.h>

/* Client library (lib/libqcel.c). Every call returns 0 or an errno value. */
int qcel_open(const char *path, int *fd);
/* After the driver restarts: closes *fd and opens the device again, retrying while it comes back (bounded).
   Contexts, buffers and queued jobs do not survive a restart: the caller re-imports its buffers and
   resubmits what it had in flight. Returns 0 or the last error. */
int qcel_reopen(int *fd, const char *path);
int qcel_version(int fd, qcel_version_t *out);
int qcel_caps(int fd, qcel_caps_t *out);
/* Grants the shared-memory object shm_fd (size bytes) to the server. */
int qcel_import(int fd, int shm_fd, uint64_t size, uint32_t *buf_id);
int qcel_release(int fd, uint32_t buf_id);
int qcel_submit(int fd, qcel_submit_t *req);
int qcel_wait(int fd, uint64_t job_id, qcel_wait_t *out);
int qcel_poll(int fd, uint64_t job_id, uint32_t *state);
int qcel_cancel(int fd, uint64_t job_id);
int qcel_stats(int fd, qcel_stats_t *out);
int qcel_config_get(int fd, qcel_config_t *out);
int qcel_config_set(int fd, const qcel_cfg *cfg, qcel_config_t *now);   /* controller; returns when applied */
int qcel_admit(int fd, const qcel_cfg *cfg, qcel_admit_t *out);          /* controller */
int qcel_contract(int fd, qcel_contract_t *c);                           /* register (flags 0) or drop (flags 1) */
int qcel_shed(int fd, uint32_t *count);                                  /* controller */
int qcel_at_risk(int fd, const char *text);                              /* controller */
int qcel_subscribe(int fd, uint32_t kind, const struct sigevent *ev);
int qcel_thermal_get(int fd, qcel_thermal_t *out);
int qcel_profile_set(int fd, const qcel_profile_t *p);                   /* controller */
int qcel_profile_clear(int fd);                                          /* controller */
#ifdef QCEL_TEST_HOOKS
int qcel_test(int fd, uint32_t kind, uint64_t arg);
#endif
/* ev must already be registered with MsgRegisterEvent(ev, fd). */
int qcel_set_event(int fd, const struct sigevent *ev);
#endif

#ifdef __cplusplus
}
#endif

#endif
