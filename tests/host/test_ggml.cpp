// The qcel ggml backend against ggml's own CPU path on a toy model, with the device emulated in software (the same
// saturating int8 GEMM the simulated device performs). Results must be bit-identical; counts say where each product ran.
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../lib/ggml/qcel_ggml.h"
#include "../ggml_toy.hpp"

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
    ggml_backend_t cpu = ggml_backend_cpu_init();
    qcel_ggml_dev dev = { nullptr, emulated_gemm, 1024, 1u << 20 };
    ggml_backend_t qb = qcel_ggml_backend_init(&dev);
    CHECK(cpu && qb && ggml_backend_is_qcel(qb));

    unsigned runs = 0, identical = 0, total_mm = 0;
    for (int mode = 0; mode < 3; mode++)
        for (unsigned seed = 1; seed <= 40; seed++) {
            toy::run_result ref = toy::run(nullptr, cpu, seed, mode);
            toy::run_result got = toy::run(qb, cpu, seed, mode);
            runs++;
            identical += ref.out.size() == got.out.size() && !std::memcmp(ref.out.data(), got.out.data(), ref.out.size() * 4);
            total_mm += got.matmuls;
        }
    qcel_ggml_stats s;
    qcel_ggml_stats_get(qb, &s);
    // mode 0 (small integers) offloads all 3 products; mode 1 (non-integer activations) offloads none of the first-layer
    // product and the rest only if the CPU result happens to be integral; mode 2 clips
    CHECK(identical == runs);
    CHECK(s.offloaded_ops + s.cpu_fallback_ops == total_mm);
    CHECK(s.offloaded_ops >= 3 * 40 && s.cpu_fallback_ops >= 40 && s.clipped_elements > 0 && s.offloaded_elements > 0);

    { // a device that refuses: the product goes to the CPU, the result is unchanged
        qcel_ggml_stats b4, af;
        toy::run_result ref = toy::run(nullptr, cpu, 7, 0);
        qcel_ggml_stats_get(qb, &b4);
        fail_next = 1;
        toy::run_result got = toy::run(qb, cpu, 7, 0);
        qcel_ggml_stats_get(qb, &af);
        CHECK(ref.out == got.out && af.cpu_fallback_ops == b4.cpu_fallback_ops + 1 && af.offloaded_ops == b4.offloaded_ops + 2);
    }
    // arguments
    CHECK(qcel_ggml_backend_init(nullptr) == nullptr);
    { qcel_ggml_dev bad = { nullptr, nullptr, 1024, 1 }; CHECK(qcel_ggml_backend_init(&bad) == nullptr); }
    ggml_backend_free(qb);
    ggml_backend_free(cpu);
    std::printf("ggml: ok (%u toy-model runs bit-identical to ggml's CPU path; %llu products offloaded, %llu on the CPU, %llu elements clipped and redone)\n",
                runs, (unsigned long long)s.offloaded_ops, (unsigned long long)s.cpu_fallback_ops, (unsigned long long)s.clipped_elements);
    return 0;
}
