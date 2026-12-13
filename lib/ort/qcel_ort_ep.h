/* ONNX Runtime execution provider for the qcel accelerator (Apache-2.0), built as a plugin library on ORT's public EP API.
 * It claims MatMulInteger nodes (int8 A and B, optional scalar int8 zero points, static 2-D shapes), runs the integer product as one
 * INT8 GEMM on the device, and leaves every other node to ORT's CPU provider.
 *
 * What maps exactly, and what does not (checked, not assumed):
 *   - The device GEMM multiplies int8 matrices into an int32 accumulator and SATURATES it to int8 on store. A value strictly between
 *     -128 and 127 is the exact int32 result; a value at either end may have been clipped and is recomputed on the host (counted).
 *   - MatMulInteger subtracts the zero points before multiplying; the differences must fit int8 to be given to the device. A node
 *     whose operands do not fit is computed on the host inside the provider (counted), never approximated.
 *   - The result is int32 integer arithmetic, so it is bit-identical to ORT's CPU provider; there is no rounding to disagree on.
 *   - QLinearMatMul, MatMul on floats and every other operator are not claimed: their requantisation or float rounding would not be
 *     reproducible from the device's saturated integer output.
 * The library exports CreateEpFactories/ReleaseEpFactory (ORT's plugin entry points) and the two functions below, which a program
 * finds with dlsym on the loaded library: the device is given by the program, the counters are read back from it.
 */
#ifndef QCEL_ORT_EP_H
#define QCEL_ORT_EP_H

#include <stdint.h>

#include "../qcel_gemm_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t nodes_seen;         /* MatMulInteger nodes ORT showed the provider */
    uint64_t nodes_claimed;      /* of those, the nodes it took */
    uint64_t device_evals;       /* evaluations whose product ran on the device */
    uint64_t host_evals;         /* evaluations computed on the host inside the provider: operands out of range, or the device refused */
    uint64_t clipped_elements;   /* results at the saturation limits, recomputed exactly on the host */
    uint64_t device_elements;    /* results taken straight from the device */
} qcel_ort_stats;

/* Names of the exported functions, for dlsym. The device is copied; pass NULL to remove it (every node then runs on the host). */
typedef int (*qcel_ort_set_device_fn)(const qcel_gemm_dev* dev);
typedef void (*qcel_ort_get_stats_fn)(qcel_ort_stats* out);
#define QCEL_ORT_SET_DEVICE "qcel_ort_ep_set_device"
#define QCEL_ORT_GET_STATS "qcel_ort_ep_get_stats"

#ifdef __cplusplus
}
#endif

#endif
