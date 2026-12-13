/* ggml backend for the qcel accelerator (Apache-2.0). It claims F32 matrix products whose operands turn out to be small
 * integers (every value an exact int8), runs them as one INT8 GEMM on the device, and hands everything else to ggml's own
 * CPU backend, so a graph's results stay bit-identical to the CPU path.
 *
 * What does and does not map onto the device (checked, not assumed):
 *   - The device GEMM multiplies int8 matrices into an int32 accumulator and SATURATES it to int8 on store. A result strictly
 *     between -128 and 127 is therefore exact; a result at either end may have been clipped.
 *   - ggml's INT8 formats (Q8_0 and friends) keep a per-block scale and accumulate in int32 then float: the block dot product
 *     of two blocks scaled to the full int8 range (127 * 127 * 32) never fits int8, so those products are NOT offloaded.
 *   - F32 products over small integers (a quantised toy network, ternary weights, small activations) are exact in float and in
 *     int32, map one-to-one onto the device GEMM, and are offloaded. Elements the device may have clipped are recomputed on the
 *     host (counted), so the result is exact either way.
 * The backend never changes a result; it only decides where a product runs. Counts are kept for every decision.
 */
#ifndef QCEL_GGML_H
#define QCEL_GGML_H

#include <stddef.h>
#include <stdint.h>

#include "ggml-backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The device side, so the backend builds and is tested without QNX. gemm computes out[M*N] = saturate_int8(in[M*K] * wt[K*N])
   with int32 accumulation, all row-major; it returns 0 or a negative error (the product is then done on the CPU). */
typedef struct {
    void *ctx;
    int (*gemm)(void *ctx, uint32_t m, uint32_t n, uint32_t k, const int8_t *in, const int8_t *wt, int8_t *out);
    uint32_t max_dim;            /* the largest M, N or K the device accepts */
    uint64_t max_tensor_bytes;   /* the largest operand or result in bytes */
} qcel_ggml_dev;

typedef struct {
    uint64_t offloaded_ops;      /* products computed on the device */
    uint64_t device_jobs;        /* GEMM jobs submitted (one per offloaded product) */
    uint64_t cpu_fallback_ops;   /* products this backend gave to the CPU: operands not int8-valued, too big, or the device refused */
    uint64_t clipped_elements;   /* result elements at the saturation limits, recomputed exactly on the host */
    uint64_t offloaded_elements; /* result elements taken straight from the device */
} qcel_ggml_stats;

ggml_backend_t qcel_ggml_backend_init(const qcel_ggml_dev *dev);
void qcel_ggml_stats_get(ggml_backend_t backend, qcel_ggml_stats *out);
int ggml_backend_is_qcel(ggml_backend_t backend);

#ifdef __cplusplus
}
#endif

#endif
