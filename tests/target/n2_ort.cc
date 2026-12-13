// N2: a toy int8 network's MatMulInteger nodes offloaded to the device through the qcel ONNX Runtime provider, bit-identical to ORT's
// CPU provider. Counts only: nodes taken, products on the device and on the host, results the guard recomputed, and that the driver
// saw exactly one job per device evaluation.
#include <dlfcn.h>

#include <cstdio>

#include "../../lib/include/qcel/qcel.h"
#include "../../lib/ort/qcel_ort_ep.h"
#include "../../lib/qcel_gemm_qnx.h"
#include "../ort_run.hpp"

int main(int argc, char** argv)
{
    const char* path = argc > 1 ? argv[1] : "/proc/boot/libqcel_ort_ep.so";
    int fd;
    qcel_stats_t before, after;
    qcel_gemm_dev dev;
    if (qcel_open("/dev/qcel/0", &fd) || qcel_stats(fd, &before) || qcel_gemm_qnx_open(fd, &dev)) { std::printf("N2 setup: FAIL device\n"); return 2; }
    void* lib = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!lib) { std::printf("N2 setup: FAIL dlopen %s: %s\n", path, dlerror()); return 2; }
    auto set_device = reinterpret_cast<qcel_ort_set_device_fn>(dlsym(lib, QCEL_ORT_SET_DEVICE));
    auto get_stats = reinterpret_cast<qcel_ort_get_stats_fn>(dlsym(lib, QCEL_ORT_GET_STATS));
    if (!set_device || !get_stats || set_device(&dev)) { std::printf("N2 setup: FAIL provider entry points\n"); return 2; }

    Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "qcel");
    env.RegisterExecutionProviderLibrary("qcel", std::basic_string<ORTCHAR_T>(path));

    unsigned runs = 0, identical = 0;
    for (int mode = 0; mode < 3; mode += 2) // small values, then large ones that saturate the device accumulator
        for (unsigned seed = 1; seed <= 20; seed++) {
            std::vector<int8_t> input;
            std::string model = ort_toy::build(seed, mode, &input);
            auto ref = ort_toy::run(env, model, input, "");
            auto got = ort_toy::run(env, model, input, "qcel");
            runs++;
            identical += ref.ok && got.ok && ref.out == got.out;
        }
    qcel_ort_stats s;
    get_stats(&s);
    qcel_stats(fd, &after);
    const bool ok = identical == runs && s.nodes_claimed == 3 * runs && s.device_evals + s.host_evals == s.nodes_claimed && s.device_evals > 0 &&
                    after.jobs_done - before.jobs_done == s.device_evals;
    std::printf("N2 ort: %s runs %u identical %u nodes_claimed %llu device_evals %llu host_evals %llu cpu_nodes_per_run 4 clipped_redone %llu device_elements %llu driver_jobs %llu\n",
                ok ? "PASS" : "FAIL", runs, identical, (unsigned long long)s.nodes_claimed, (unsigned long long)s.device_evals, (unsigned long long)s.host_evals,
                (unsigned long long)s.clipped_elements, (unsigned long long)s.device_elements, (unsigned long long)(after.jobs_done - before.jobs_done));
    return ok ? 0 : 1;
}
