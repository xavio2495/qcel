#ifndef QCEL_CORE_REFOPS_H
#define QCEL_CORE_REFOPS_H

#include <stdint.h>
#include "cost.h"

/* What the accelerator does to its operands, on the CPU: INT8 operands, INT32 accumulation, saturating store to INT8,
   and the checks a device makes on a descriptor. Plain C, no QNX. Layouts (row-major, one byte per element):
     GEMM  in[M][K]  wt[K][N]  out[M][N]            out = sat(sum_k in*wt)
     CONV  in[H][W][Ci]  wt[Co][k][k][Ci]  out[Ho][Wo][Co], Ho = (H-k)/s+1, Wo = (W-k)/s+1, no padding
     RELU  out[i] = max(0, in[i]), no weights
   The device-side limits (tensor bytes, dimension, MAC count) come in as the same parameters the driver reads. */

/* 0 when the job is well formed for the limits (0 limits are not checked): known op, every dimension 1..max_dim (CONV:
   also <= 65535 and a kernel that fits), unused dimensions zero, every length exactly what the shape demands, no overflow.
   Otherwise QCEL_E_BADDESC (1). */
int qcel_ref_check(const qcel_job *j, const qcel_cost_params *lim);

/* Runs the job. in, wt and out have the lengths in j (wt may be NULL when wt_len is 0). Returns 0, or 1 if the job does not
   pass qcel_ref_check without limits (nothing is written then). */
int qcel_ref_run(const qcel_job *j, const int8_t *in, const int8_t *wt, int8_t *out);

#endif
