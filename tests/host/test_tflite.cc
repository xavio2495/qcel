// The qcel TFLite delegate against TFLite's own CPU kernels on a toy int8 network, with the device emulated in software (the same
// saturating int8 GEMM the simulated device performs). Outputs must be bit-identical; counts say where each node ran.
#include <cstdio>
#include <cstdlib>

#include "../../lib/tflite/qcel_tflite.h"
#include "../tflite_toy.hpp"

#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

static int fail_next;
static int emulated_gemm(void*, uint32_t m, uint32_t n, uint32_t k, const int8_t* in, const int8_t* wt, int8_t* out)
{
    if (fail_next) { fail_next = 0; return -1; }
    for (uint32_t i = 0; i < m; i++)
        for (uint32_t j = 0; j < n; j++) {
            int32_t acc = 0;
            for (uint32_t t = 0; t < k; t++) acc += static_cast<int32_t>(in[i * k + t]) * wt[t * n + j];
            out[i * n + j] = static_cast<int8_t>(acc > 127 ? 127 : acc < -128 ? -128 : acc);
        }
    return 0;
}

int main()
{
    qcel_gemm_dev dev = { nullptr, emulated_gemm, 1024, 1u << 20 };
    qcel_tflite* h = qcel_tflite_create(&dev);
    CHECK(h);
    unsigned runs = 0, identical = 0, identical_optimized = 0, optimized_vs_ref = 0;
    int cpu_nodes = -1, partitions = -1;
    for (int mode = 0; mode < 3; mode++)
        for (unsigned seed = 1; seed <= 40; seed++) {
            std::vector<int8_t> input;
            auto buf = tflite_toy::build(seed, mode, &input);
            auto ref = tflite_toy::run(buf, input, nullptr, true);
            auto opt = tflite_toy::run(buf, input, nullptr, false);
            auto got = tflite_toy::run(buf, input, qcel_tflite_delegate(h), true);
            CHECK(ref.ok && opt.ok && got.ok);
            runs++;
            identical += ref.out == got.out;
            identical_optimized += opt.out == got.out;
            optimized_vs_ref += opt.out == ref.out;
            cpu_nodes = got.cpu_nodes; partitions = got.delegated_partitions;
        }
    qcel_tflite_stats s;
    qcel_tflite_stats_get(h, &s);
    CHECK(identical == runs);
    CHECK(partitions == 2 && cpu_nodes == 1); // FC | TANH on TFLite | FC+FC
    CHECK(s.delegated_nodes == 3 * runs);
    CHECK(s.device_evals + s.host_evals == 3 * runs);
    CHECK(s.host_evals >= 40 && s.device_evals >= 40);       // mode 1 forces the host path, the others use the device
    CHECK(s.clipped_elements > 0 && s.device_elements > 0);  // mode 2 saturates
    { // a device that refuses: the host inside the delegate does the node, the output is unchanged
        qcel_tflite_stats b4, af;
        std::vector<int8_t> input;
        auto buf = tflite_toy::build(7, 0, &input);
        auto ref = tflite_toy::run(buf, input, nullptr, true);
        qcel_tflite_stats_get(h, &b4);
        fail_next = 1;
        auto got = tflite_toy::run(buf, input, qcel_tflite_delegate(h), true);
        qcel_tflite_stats_get(h, &af);
        CHECK(ref.out == got.out && af.host_evals == b4.host_evals + 1 && af.device_evals == b4.device_evals + 2);
    }
    CHECK(qcel_tflite_create(nullptr) == nullptr);
    { qcel_gemm_dev bad = { nullptr, nullptr, 1024, 1 }; CHECK(qcel_tflite_create(&bad) == nullptr); }
    qcel_tflite_destroy(h);
    std::printf("tflite: ok (%u toy-network runs bit-identical to TFLite's reference kernels (its optimized kernels agree with the reference on %u of them, with the delegate on %u); %llu FC evaluations on the device, %llu on the host, %llu accumulators clipped and redone)\n",
                runs, optimized_vs_ref, identical_optimized, (unsigned long long)s.device_evals, (unsigned long long)s.host_evals, (unsigned long long)s.clipped_elements);
    return 0;
}
