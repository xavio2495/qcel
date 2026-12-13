// A toy quantised network on ggml, shared by the host test and the guest check. Three matrix products with clamp and ReLU
// between them, every value a small integer carried in F32, so the products are exact in float and map onto the INT8 GEMM.
#pragma once

#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

#include "ggml-alloc.h"
#include "ggml-backend.h"
#include "ggml-cpu.h"
#include "ggml.h"

namespace toy {

constexpr int K = 16, H = 16, M = 8, OUT = 4;

struct run_result {
    std::vector<float> out;
    unsigned matmuls = 0;    // MUL_MAT nodes in the graph
    unsigned other_ops = 0;  // every other non-view node (clamp, relu): always the CPU's
};

// accel may be null (CPU only). mode 0: small integers (offloadable), 1: non-integer activations (must stay on the CPU),
// 2: large integers (every product clips at the device's limits).
inline run_result run(ggml_backend_t accel, ggml_backend_t cpu, unsigned seed, int mode)
{
    std::mt19937 rng(seed);
    auto pick = [&](int lo, int hi) { return static_cast<float>(lo + static_cast<int>(rng() % static_cast<unsigned>(hi - lo + 1))); };

    ggml_init_params wp{ ggml_tensor_overhead() * 8, nullptr, true };
    ggml_context* cw = ggml_init(wp);
    ggml_tensor* x = ggml_new_tensor_2d(cw, GGML_TYPE_F32, K, M);
    ggml_tensor* w1 = ggml_new_tensor_2d(cw, GGML_TYPE_F32, K, H);
    ggml_tensor* w2 = ggml_new_tensor_2d(cw, GGML_TYPE_F32, H, H);
    ggml_tensor* w3 = ggml_new_tensor_2d(cw, GGML_TYPE_F32, H, OUT);
    ggml_backend_buffer_t wbuf = ggml_backend_alloc_ctx_tensors_from_buft(cw, ggml_backend_cpu_buffer_type());

    std::vector<float> xd(static_cast<size_t>(K * M)), d1(static_cast<size_t>(K * H)), d2(static_cast<size_t>(H * H)), d3(static_cast<size_t>(H * OUT));
    const int wr = mode == 2 ? 100 : 2, xr = mode == 2 ? 120 : 3;
    for (auto& v : xd) v = mode == 1 ? static_cast<float>(rng() % 1000) / 37.0f - 13.0f : pick(-xr, xr);
    for (auto& v : d1) v = pick(-wr, wr);
    for (auto& v : d2) v = (rng() % 3 == 0) ? pick(-wr, wr) : 0.0f; // sparse
    for (auto& v : d3) v = pick(-1, 1);
    ggml_backend_tensor_set(x, xd.data(), 0, xd.size() * 4); ggml_backend_tensor_set(w1, d1.data(), 0, d1.size() * 4);
    ggml_backend_tensor_set(w2, d2.data(), 0, d2.size() * 4); ggml_backend_tensor_set(w3, d3.data(), 0, d3.size() * 4);

    ggml_init_params gp{ ggml_tensor_overhead() * 32 + ggml_graph_overhead(), nullptr, true };
    ggml_context* cg = ggml_init(gp);
    ggml_tensor* h1 = ggml_relu(cg, ggml_clamp(cg, ggml_mul_mat(cg, w1, x), -128.0f, 127.0f));
    ggml_tensor* h2 = ggml_relu(cg, ggml_clamp(cg, ggml_mul_mat(cg, w2, h1), -128.0f, 127.0f));
    ggml_tensor* y = ggml_clamp(cg, ggml_mul_mat(cg, w3, h2), -128.0f, 127.0f);
    ggml_cgraph* g = ggml_new_graph(cg);
    ggml_build_forward_expand(g, y);

    run_result r;
    for (int i = 0; i < ggml_graph_n_nodes(g); i++) {
        const ggml_tensor* n = ggml_graph_node(g, i);
        if (n->op == GGML_OP_MUL_MAT) r.matmuls++;
        else if (n->op != GGML_OP_NONE && n->op != GGML_OP_VIEW && n->op != GGML_OP_RESHAPE) r.other_ops++;
    }
    ggml_backend_t list[2] = { accel, cpu };
    ggml_backend_sched_t sched = accel ? ggml_backend_sched_new(list, nullptr, 2, 64, false, false)
                                       : ggml_backend_sched_new(list + 1, nullptr, 1, 64, false, false);
    ggml_backend_sched_alloc_graph(sched, g);
    ggml_backend_sched_graph_compute(sched, g);
    r.out.resize(static_cast<size_t>(OUT * M));
    ggml_backend_tensor_get(y, r.out.data(), 0, r.out.size() * 4);
    ggml_backend_sched_free(sched);
    ggml_backend_buffer_free(wbuf);
    ggml_free(cg); ggml_free(cw);
    return r;
}

} // namespace toy
