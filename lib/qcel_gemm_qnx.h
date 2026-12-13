#ifndef QCEL_GEMM_QNX_H
#define QCEL_GEMM_QNX_H

#include "qcel_gemm_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The device over an open qcel connection (qcel_open): three 1 MiB shared buffers imported once, then one GEMM job per product.
   Returns 0 or -1. */
int qcel_gemm_qnx_open(int fd, qcel_gemm_dev* out);

#ifdef __cplusplus
}
#endif

#endif
