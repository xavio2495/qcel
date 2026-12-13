/* TFLite delegate for the qcel accelerator (Apache-2.0). It claims int8 FULLY_CONNECTED nodes, runs the integer accumulation on
 * the device as one INT8 GEMM, and applies bias, requantisation and the fused activation with TFLite's own arithmetic, so the
 * node's output is bit-identical to TFLite's reference int8 kernel. Every other node stays with TFLite's CPU kernels.
 *
 * What maps exactly, and what does not (checked, not assumed):
 *   - The device GEMM multiplies int8 matrices into an int32 accumulator and SATURATES it to int8 on store. An accumulator value
 *     strictly between -128 and 127 is exact; one at either end may have been clipped and is recomputed on the host (counted).
 *     The bias add and the requantisation are applied afterwards from that exact accumulator. The requantisation is the reference
 *     kernel's: round(acc * in_scale * filter_scale / out_scale) in double, ties away from zero.
 *   - TFLite's optimized kernels (gemmlowp or ruy, SIMD or not) do the same step in fixed point and round some ties differently, so
 *     TFLite's own kernels differ from each other by one on those ties; the reference kernel is the only definition to match.
 *   - The device multiplies raw int8 values. TFLite's int8 node multiplies (input - input_zero_point); that difference must itself
 *     fit int8, so a node whose input would not fit is computed on the host inside the delegate (counted), never approximated.
 *   - Supported: int8 input and output, a constant 2-D int8 filter with zero point 0 and one scale, an optional constant int32 bias,
 *     static shapes, the default weights format. Anything else is left to TFLite.
 * The delegate never changes a result; it only decides where the accumulation runs.
 */
#ifndef QCEL_TFLITE_H
#define QCEL_TFLITE_H

#include <stdint.h>

#include "../qcel_gemm_dev.h"
#include "tensorflow/lite/core/c/common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t delegated_nodes;    /* FULLY_CONNECTED nodes this delegate took from TFLite (counted when the graph is prepared) */
    uint64_t device_evals;       /* node evaluations whose accumulation ran on the device */
    uint64_t host_evals;         /* node evaluations computed on the host inside the delegate: operands out of range, or the device refused */
    uint64_t clipped_elements;   /* accumulators at the saturation limits, recomputed exactly on the host */
    uint64_t device_elements;    /* accumulators taken straight from the device */
} qcel_tflite_stats;

typedef struct qcel_tflite qcel_tflite;

qcel_tflite* qcel_tflite_create(const qcel_gemm_dev* dev); /* NULL on a bad device description */
TfLiteDelegate* qcel_tflite_delegate(qcel_tflite* h);       /* valid until qcel_tflite_destroy */
void qcel_tflite_stats_get(const qcel_tflite* h, qcel_tflite_stats* out);
void qcel_tflite_destroy(qcel_tflite* h);                   /* destroy the interpreter first */

#ifdef __cplusplus
}
#endif

#endif
