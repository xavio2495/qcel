// The qcel ONNX Runtime provider against ORT's CPU provider on a toy int8 network, with the device emulated in software (the same
// saturating int8 GEMM the simulated device performs). Outputs must be bit-identical; counts say where each product ran.
#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>

#include "../../lib/ort/qcel_ort_ep.h"
#include "../ort_run.hpp"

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

int main(int argc, char** argv)
{
    CHECK(argc == 2);
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL);
    CHECK(lib);
    auto set_device = reinterpret_cast<qcel_ort_set_device_fn>(dlsym(lib, QCEL_ORT_SET_DEVICE));
    auto get_stats = reinterpret_cast<qcel_ort_get_stats_fn>(dlsym(lib, QCEL_ORT_GET_STATS));
    CHECK(set_device && get_stats);

    Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "qcel");
    env.RegisterExecutionProviderLibrary("qcel", std::basic_string<ORTCHAR_T>(argv[1]));
    qcel_gemm_dev dev = { nullptr, emulated_gemm, 1024, 1u << 20 };
    CHECK(set_device(&dev) == 0);

    unsigned runs = 0, identical = 0;
    for (int mode = 0; mode < 3; mode++)
        for (unsigned seed = 1; seed <= 30; seed++) {
            std::vector<int8_t> input;
            std::string model = ort_toy::build(seed, mode, &input);
            auto ref = ort_toy::run(env, model, input, "");
            auto got = ort_toy::run(env, model, input, "qcel");
            CHECK(ref.ok && got.ok);
            runs++;
            identical += ref.out == got.out;
        }
    qcel_ort_stats s;
    get_stats(&s);
    CHECK(identical == runs);
    CHECK(s.nodes_claimed == 3 * runs);                      // every MatMulInteger, nothing else
    CHECK(s.device_evals + s.host_evals == 3 * runs);
    CHECK(s.host_evals >= 30 && s.device_evals >= 30);       // mode 1 forces the host path, the others use the device
    CHECK(s.clipped_elements > 0 && s.device_elements > 0);  // mode 2 saturates
    { // a device that refuses: the host inside the provider does the node, the output is unchanged
        qcel_ort_stats b4, af;
        std::vector<int8_t> input;
        std::string model = ort_toy::build(7, 0, &input);
        auto ref = ort_toy::run(env, model, input, "");
        get_stats(&b4);
        fail_next = 1;
        auto got = ort_toy::run(env, model, input, "qcel");
        get_stats(&af);
        CHECK(ref.out == got.out && af.host_evals == b4.host_evals + 1 && af.device_evals == b4.device_evals + 2);
    }
    { // no device at all: everything runs on the host and is still exact
        std::vector<int8_t> input;
        std::string model = ort_toy::build(9, 2, &input);
        CHECK(set_device(nullptr) == 0);
        qcel_ort_stats b4, af;
        get_stats(&b4);
        auto ref = ort_toy::run(env, model, input, "");
        auto got = ort_toy::run(env, model, input, "qcel");
        get_stats(&af);
        CHECK(ref.out == got.out && af.host_evals == b4.host_evals + 3 && af.device_evals == b4.device_evals);
        CHECK(set_device(&dev) == 0);
    }
    { qcel_gemm_dev bad = { nullptr, nullptr, 1024, 1 }; CHECK(set_device(&bad) != 0); }
    std::printf("ort: ok (%u toy-network runs bit-identical to ORT's CPU provider; %llu products on the device, %llu on the host, %llu results clipped and redone)\n",
                runs, (unsigned long long)s.device_evals, (unsigned long long)s.host_evals, (unsigned long long)s.clipped_elements);
    return 0;
}
