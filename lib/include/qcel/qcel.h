/*
 * qcel client ABI, version 1.1 (FROZEN).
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
#define QCEL_ABI_MINOR 1

/* Compile-time check usable in C99. */
#define QCEL_STATIC_ASSERT(name, cond) typedef char qcel_assert_##name[(cond) ? 1 : -1]

/* Completion status (u16 in the completion record). */
enum {
    QCEL_E_OK = 0,
    QCEL_E_BADDESC = 1,
    QCEL_E_DMA = 2,
    QCEL_E_BUDGET = 3,
    QCEL_E_RESET = 4,
    QCEL_E_CTX_KILLED = 5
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
    QCEL_TEST_FAKE_FAULT = 103 /* the IOMMU fault path sees a fault at `arg` that no job caused */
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
