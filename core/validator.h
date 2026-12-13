#ifndef QCEL_VALIDATOR_H
#define QCEL_VALIDATOR_H

#include <stdint.h>
#include "cost.h"

#define QCEL_MAX_BUFS 64

/* Typed results. Negative values; 0 is success. */
enum {
    QCEL_OK = 0,
    QCEL_E_INVAL = -1,  /* NULL argument, unknown op, zero-length where data is required */
    QCEL_E_PERM = -2,   /* buf_id unknown, released, or owned by another context */
    QCEL_E_RANGE = -3,  /* offset + len does not fit the buffer, or overflows */
    QCEL_E_DIMS = -4,   /* dims overflow, are zero, or do not match the lengths */
    QCEL_E_2BIG = -5,   /* estimated cycles exceed the cap, or cannot be computed */
    QCEL_E_NOSPC = -6,  /* buffer table full */
    QCEL_E_EXIST = -7,  /* buffer id already in use */
    QCEL_E_UNSCHED = -8 /* no response-time bound within the deadline */
};

/* A client context's identity. 64 bits, never 0, never reused within a run: buffers are tied to their owner by this value, so a
   32-bit counter that wrapped would hand a new client the id of a live one. */
typedef uint64_t qcel_ctx_id_t;

/* The next id from *counter (which starts at 0), or 0 once the counter is used up (about 2^64 opens: not reachable). */
qcel_ctx_id_t qcel_ctx_id_next(qcel_ctx_id_t *counter);

typedef struct {
    uint32_t id;
    qcel_ctx_id_t ctx;     /* never 0 */
    uint64_t size;
    uint8_t used;
} qcel_buf;

typedef struct { qcel_buf bufs[QCEL_MAX_BUFS]; } qcel_bufs;

typedef struct {
    uint32_t buf_id;
    uint64_t off;
    uint32_t len;
} qcel_ref;

typedef struct {
    uint16_t op;
    qcel_ref in, wt, out; /* RELU: wt.len must be 0 and wt.buf_id is ignored */
    uint32_t d[6];        /* as in qcel_job */
} qcel_subreq;

void qcel_bufs_init(qcel_bufs *t);
int qcel_bufs_add(qcel_bufs *t, uint32_t id, uint64_t ctx, uint64_t size);
/* Table slot of a live buffer, or -1. */
int qcel_bufs_slot(const qcel_bufs *t, uint32_t id);

/* Checks a submit from context `ctx` against its buffers, shape and cap.
   On QCEL_OK, *est_out holds the estimate and every reference lies inside a
   buffer owned by ctx. On error *est_out is untouched. */
int qcel_validate_submit(const qcel_bufs *t, uint64_t ctx, const qcel_subreq *s,
                         const qcel_cost_params *p, uint64_t max_job_cycles,
                         uint64_t *est_out);

#endif
