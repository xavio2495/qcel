// N3: a toy model's matrix products offloaded to the device through the qcel ggml backend, bit-identical to ggml's CPU path.
// Counts only: how many products ran on the device and on the CPU, how many elements the guard recomputed, and that the
// driver saw exactly one job per offloaded product.
#include <cstdio>
#include <cstring>

#include "../../lib/include/qcel/qcel.h"
#include "../../lib/qcel_gemm_qnx.h"
#include "../../lib/ggml/qcel_ggml.h"
#include "../ggml_toy.hpp"

int main()
{
    int fd;
    qcel_stats_t before, after;
    qcel_ggml_dev dev;
    if (qcel_open("/dev/qcel/0", &fd) || qcel_stats(fd, &before) || qcel_gemm_qnx_open(fd, &dev)) { std::printf("N3 setup: FAIL\n"); return 2; }
    ggml_backend_t cpu = ggml_backend_cpu_init();
    ggml_backend_t qb = qcel_ggml_backend_init(&dev);
    if (!cpu || !qb) { std::printf("N3 setup: FAIL backends\n"); return 2; }

    unsigned runs = 0, identical = 0, matmuls = 0, other = 0;
    for (int mode = 0; mode < 3; mode += 2) // small integers, then large ones that clip
        for (unsigned seed = 1; seed <= 30; seed++) {
            toy::run_result ref = toy::run(nullptr, cpu, seed, mode), got = toy::run(qb, cpu, seed, mode);
            runs++;
            identical += ref.out.size() == got.out.size() && !std::memcmp(ref.out.data(), got.out.data(), ref.out.size() * 4);
            matmuls += got.matmuls; other += got.other_ops;
        }
    qcel_ggml_stats s;
    qcel_ggml_stats_get(qb, &s);
    qcel_stats(fd, &after);
    const bool jobs_match = after.jobs_done - before.jobs_done == s.device_jobs;
    const bool ok = identical == runs && s.offloaded_ops + s.cpu_fallback_ops == matmuls && s.offloaded_ops > 0 && jobs_match;
    std::printf("N3 ggml: %s runs %u identical %u matmuls %u offloaded %llu cpu_fallback %llu other_cpu_ops %u clipped_redone %llu device_elements %llu driver_jobs %llu\n",
                ok ? "PASS" : "FAIL", runs, identical, matmuls, (unsigned long long)s.offloaded_ops, (unsigned long long)s.cpu_fallback_ops, other,
                (unsigned long long)s.clipped_elements, (unsigned long long)s.offloaded_elements, (unsigned long long)(after.jobs_done - before.jobs_done));
    return ok ? 0 : 1;
}
