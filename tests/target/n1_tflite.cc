// N1: a toy int8 network's FULLY_CONNECTED nodes offloaded to the device through the qcel TFLite delegate, bit-identical to
// TFLite's reference kernels (its optimized kernels are compared and counted too). Counts only: nodes taken by the delegate, evaluations on the device and on the host, accumulators the
// guard recomputed, and that the driver saw exactly one job per device evaluation.
#include <cstdio>

#include "../../lib/include/qcel/qcel.h"
#include "../../lib/qcel_gemm_qnx.h"
#include "../../lib/tflite/qcel_tflite.h"
#include "../tflite_toy.hpp"

int main()
{
    int fd;
    qcel_stats_t before, after;
    qcel_gemm_dev dev;
    if (qcel_open("/dev/qcel/0", &fd) || qcel_stats(fd, &before) || qcel_gemm_qnx_open(fd, &dev)) { std::printf("N1 setup: FAIL\n"); return 2; }
    qcel_tflite* h = qcel_tflite_create(&dev);
    if (!h) { std::printf("N1 setup: FAIL delegate\n"); return 2; }

    unsigned runs = 0, identical = 0, optimized_identical = 0;
    int cpu_nodes = 0, partitions = 0;
    for (int mode = 0; mode < 3; mode += 2) // small values, then large ones that saturate the device accumulator
        for (unsigned seed = 1; seed <= 30; seed++) {
            std::vector<int8_t> input;
            auto buf = tflite_toy::build(seed, mode, &input);
            auto ref = tflite_toy::run(buf, input, nullptr, true);
            auto opt = tflite_toy::run(buf, input, nullptr, false);
            auto got = tflite_toy::run(buf, input, qcel_tflite_delegate(h), true);
            runs++;
            identical += ref.ok && got.ok && ref.out == got.out;
            optimized_identical += opt.ok && got.ok && opt.out == got.out;
            cpu_nodes = got.cpu_nodes; partitions = got.delegated_partitions;
        }
    qcel_tflite_stats s;
    qcel_tflite_stats_get(h, &s);
    qcel_stats(fd, &after);
    const bool jobs_match = after.jobs_done - before.jobs_done == s.device_evals;
    const bool ok = identical == runs && s.device_evals + s.host_evals == s.delegated_nodes && s.device_evals > 0 && jobs_match && cpu_nodes == 1 && partitions == 2;
    std::printf("N1 tflite: %s runs %u identical_to_reference %u identical_to_optimized %u delegated_nodes %llu device_evals %llu host_evals %llu cpu_nodes_per_run %d partitions %d clipped_redone %llu device_elements %llu driver_jobs %llu\n",
                ok ? "PASS" : "FAIL", runs, identical, optimized_identical, (unsigned long long)s.delegated_nodes, (unsigned long long)s.device_evals, (unsigned long long)s.host_evals,
                cpu_nodes, partitions, (unsigned long long)s.clipped_elements, (unsigned long long)s.device_elements, (unsigned long long)(after.jobs_done - before.jobs_done));
    qcel_tflite_destroy(h);
    return ok ? 0 : 1;
}
