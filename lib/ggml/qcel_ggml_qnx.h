#ifndef QCEL_GGML_QNX_H
#define QCEL_GGML_QNX_H

#include "qcel_ggml.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The device side of the backend over an open qcel connection (qcel_open): three 1 MiB shared buffers imported once, then one
   GEMM job per product. Returns 0 or -1. */
int qcel_ggml_qnx_open(int fd, qcel_ggml_dev* out);

#ifdef __cplusplus
}
#endif

#endif
