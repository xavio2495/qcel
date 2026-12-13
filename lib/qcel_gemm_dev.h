/* The device side that accelerator adapters (ggml, TFLite) share: one INT8 GEMM, so the adapters build and are tested without QNX. */
#ifndef QCEL_GEMM_DEV_H
#define QCEL_GEMM_DEV_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* gemm computes out[M*N] = saturate_int8(in[M*K] * wt[K*N]) with int32 accumulation, all row-major; it returns 0 or a negative
   error (the caller then does the product itself). */
typedef struct {
    void *ctx;
    int (*gemm)(void *ctx, uint32_t m, uint32_t n, uint32_t k, const int8_t *in, const int8_t *wt, int8_t *out);
    uint32_t max_dim;            /* the largest M, N or K the device accepts */
    uint64_t max_tensor_bytes;   /* the largest operand or result in bytes */
} qcel_gemm_dev;

#ifdef __cplusplus
}
#endif

#endif
