#ifndef QCEL_QCEL_H
#define QCEL_QCEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QCEL_ABI_MAJOR 1
#define QCEL_ABI_MINOR 0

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
    uint32_t reserved;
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
} qcel_caps_t;

typedef struct {
    qcel_hdr hdr;
    int32_t shm_fd;               /* in */
    uint32_t flags;               /* in */
    uint64_t size;                /* in */
    uint32_t buf_id;              /* out */
    uint32_t reserved;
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
    uint64_t timeout_ns;          /* in; 0 means wait forever */
    uint16_t status;              /* out: QCEL_E_* completion status */
    uint16_t reserved0;
    uint32_t reserved1;
    uint64_t cycles;              /* out */
} qcel_wait_t;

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

QCEL_STATIC_ASSERT(version_size, sizeof(qcel_version_t) == 16);
QCEL_STATIC_ASSERT(caps_size, sizeof(qcel_caps_t) == 64);
QCEL_STATIC_ASSERT(import_size, sizeof(qcel_import_t) == 32);
QCEL_STATIC_ASSERT(release_size, sizeof(qcel_release_t) == 16);
QCEL_STATIC_ASSERT(submit_size, sizeof(qcel_submit_t) == 104);
QCEL_STATIC_ASSERT(wait_size, sizeof(qcel_wait_t) == 40);
QCEL_STATIC_ASSERT(poll_size, sizeof(qcel_poll_t) == 24);
QCEL_STATIC_ASSERT(cancel_size, sizeof(qcel_cancel_t) == 16);
QCEL_STATIC_ASSERT(submit_dims_off, offsetof(qcel_submit_t, dims) == 64);
QCEL_STATIC_ASSERT(submit_job_off, offsetof(qcel_submit_t, job_id) == 88);

/* devctl numbers. On QNX the macros come from <devctl.h>; elsewhere a local
   shim gives each command a distinct number so host tests can check them. */
#ifdef __QNX__
#include <devctl.h>
#define QCEL_DCMD_CLASS 0x51 /* class id; confirm against the SDP before relying on it */
#define QCEL_DIO_NONE(cmd)  __DION(QCEL_DCMD_CLASS, cmd)
#define QCEL_DIO_IN(cmd, t) __DIOT(QCEL_DCMD_CLASS, cmd, t)
#define QCEL_DIO_OUT(cmd, t) __DIOF(QCEL_DCMD_CLASS, cmd, t)
#define QCEL_DIO_INOUT(cmd, t) __DIOTF(QCEL_DCMD_CLASS, cmd, t)
#else
#define QCEL_DCMD_CLASS 0x51
#define QCEL_DIO_NONE(cmd)  (((uint32_t)QCEL_DCMD_CLASS << 8) | (cmd))
#define QCEL_DIO_IN(cmd, t) (QCEL_DIO_NONE(cmd) | (1u << 30) | ((uint32_t)sizeof(t) << 16))
#define QCEL_DIO_OUT(cmd, t) (QCEL_DIO_NONE(cmd) | (2u << 30) | ((uint32_t)sizeof(t) << 16))
#define QCEL_DIO_INOUT(cmd, t) (QCEL_DIO_NONE(cmd) | (3u << 30) | ((uint32_t)sizeof(t) << 16))
#endif

#define DCMD_QCEL_VERSION QCEL_DIO_OUT(1, qcel_version_t)
#define DCMD_QCEL_CAPS    QCEL_DIO_OUT(2, qcel_caps_t)
#define DCMD_QCEL_IMPORT  QCEL_DIO_INOUT(3, qcel_import_t)
#define DCMD_QCEL_RELEASE QCEL_DIO_IN(4, qcel_release_t)
#define DCMD_QCEL_SUBMIT  QCEL_DIO_INOUT(5, qcel_submit_t)
#define DCMD_QCEL_WAIT    QCEL_DIO_INOUT(6, qcel_wait_t)
#define DCMD_QCEL_POLL    QCEL_DIO_INOUT(7, qcel_poll_t)
#define DCMD_QCEL_CANCEL  QCEL_DIO_IN(8, qcel_cancel_t)

#ifdef __cplusplus
}
#endif

#endif
