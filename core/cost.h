#ifndef QCEL_COST_H
#define QCEL_COST_H

#include <stdint.h>

enum { QCEL_OP_GEMM = 1, QCEL_OP_CONV = 2, QCEL_OP_RELU = 3 };

typedef struct {
    uint32_t macs_per_cycle;      /* > 0 */
    uint32_t dma_bytes_per_cycle; /* > 0 */
    uint32_t job_overhead;
    uint32_t sram_bytes;
    uint32_t refetch_factor;      /* multiplier on bytes that do not fit SRAM */
    /* Device limits; 0 means unknown (the device refuses instead). */
    uint64_t max_tensor_bytes;    /* per operand */
    uint64_t max_macs;            /* per job */
    uint32_t max_dim;             /* per dimension */
} qcel_cost_params;

typedef struct {
    uint16_t op;
    uint32_t in_len, wt_len, out_len;
    /* GEMM: d[0..2] = M, N, K.
       CONV: d[0..5] = H, W, C_in, C_out, kernel, stride (no padding).
       RELU: unused. */
    uint32_t d[6];
} qcel_job;

#define QCEL_CYCLES_INVALID UINT64_MAX

/* MAC count of the job; QCEL_CYCLES_INVALID for an unknown op, degenerate CONV or overflow. */
uint64_t qcel_job_macs(const qcel_job *j);

/* Estimated device cycles for the job; QCEL_CYCLES_INVALID for an unknown op,
   bad params, a CONV whose kernel exceeds the input or has zero stride, or a
   result that overflows 64 bits. Callers treat INVALID as over any cap. */
uint64_t qcel_estimate_cycles(const qcel_cost_params *p, const qcel_job *j);

#endif
