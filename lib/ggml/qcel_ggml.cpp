// ggml backend for the qcel accelerator. See qcel_ggml.h for what is offloaded and why.
#include "qcel_ggml.h"

#include <cstring>
#include <memory>
#include <vector>

#include "ggml-backend-impl.h"
#include "ggml-cpu.h"
#include "ggml.h"

namespace {

struct context {
    qcel_ggml_dev dev;
    ggml_backend_t cpu = nullptr;
    qcel_ggml_stats stats{};
    std::vector<int8_t> in, wt, out;
};

const char* backend_name(ggml_backend_t) { return "qcel"; }

void backend_free(ggml_backend_t backend)
{
    auto* c = static_cast<context*>(backend->context);
    if (c->cpu) ggml_backend_free(c->cpu);
    delete c;
    delete backend;
}

bool all_int8(const ggml_tensor* t)
{
    const float* p = static_cast<const float*>(t->data);
    const int64_t n = ggml_nelements(t);
    for (int64_t i = 0; i < n; i++) {
        const float v = p[i];
        if (!(v >= -128.0f && v <= 127.0f) || v != static_cast<float>(static_cast<int>(v))) return false; // NaN fails the first test
    }
    return true;
}

// The product on ggml's own CPU backend: a one-node graph over the same data, so the result is what the CPU path gives.
bool cpu_matmul(context* c, ggml_tensor* node)
{
    ggml_init_params ip{ ggml_tensor_overhead() * 8 + ggml_graph_overhead() + 1024, nullptr, true };
    ggml_context* ctx = ggml_init(ip);
    if (!ctx) return false;
    ggml_tensor* a = ggml_new_tensor_2d(ctx, node->src[0]->type, node->src[0]->ne[0], node->src[0]->ne[1]);
    ggml_tensor* b = ggml_new_tensor_2d(ctx, node->src[1]->type, node->src[1]->ne[0], node->src[1]->ne[1]);
    a->data = node->src[0]->data; b->data = node->src[1]->data;
    ggml_tensor* r = ggml_mul_mat(ctx, a, b);
    r->data = node->data;
    ggml_cgraph* g = ggml_new_graph(ctx);
    ggml_build_forward_expand(g, r);
    const bool ok = ggml_backend_graph_compute(c->cpu, g) == GGML_STATUS_SUCCESS;
    ggml_free(ctx);
    return ok;
}

// out[m][n] = sum_k in[m][k] * w[n][k], exactly, as float (integers below 2^24 are exact in any order)
float exact_dot(const ggml_tensor* src0, const ggml_tensor* src1, int64_t m, int64_t n)
{
    const int64_t K = src0->ne[0];
    const float* w = static_cast<const float*>(src0->data) + n * K;
    const float* x = static_cast<const float*>(src1->data) + m * K;
    int32_t acc = 0;
    for (int64_t k = 0; k < K; k++) acc += static_cast<int32_t>(x[k]) * static_cast<int32_t>(w[k]);
    return static_cast<float>(acc);
}

ggml_status matmul(context* c, ggml_tensor* node)
{
    const ggml_tensor* src0 = node->src[0]; // weights: N rows of K
    const ggml_tensor* src1 = node->src[1]; // activations: M rows of K
    const int64_t K = src0->ne[0], N = src0->ne[1], M = src1->ne[1];
    const qcel_ggml_dev& d = c->dev;

    bool offload = K > 0 && N > 0 && M > 0 && static_cast<uint64_t>(K) <= d.max_dim && static_cast<uint64_t>(N) <= d.max_dim &&
                   static_cast<uint64_t>(M) <= d.max_dim && static_cast<uint64_t>(M * K) <= d.max_tensor_bytes &&
                   static_cast<uint64_t>(K * N) <= d.max_tensor_bytes && static_cast<uint64_t>(M * N) <= d.max_tensor_bytes &&
                   all_int8(src0) && all_int8(src1);
    if (offload) {
        c->in.resize(static_cast<size_t>(M * K)); c->wt.resize(static_cast<size_t>(K * N)); c->out.resize(static_cast<size_t>(M * N));
        const float* x = static_cast<const float*>(src1->data);
        const float* w = static_cast<const float*>(src0->data);
        for (int64_t i = 0; i < M * K; i++) c->in[static_cast<size_t>(i)] = static_cast<int8_t>(x[i]);
        for (int64_t n = 0; n < N; n++)
            for (int64_t k = 0; k < K; k++) c->wt[static_cast<size_t>(k * N + n)] = static_cast<int8_t>(w[n * K + k]);
        if (d.gemm(d.ctx, static_cast<uint32_t>(M), static_cast<uint32_t>(N), static_cast<uint32_t>(K), c->in.data(), c->wt.data(), c->out.data()) != 0)
            offload = false; // the device refused: the CPU does it
    }
    if (!offload) {
        c->stats.cpu_fallback_ops++;
        return cpu_matmul(c, node) ? GGML_STATUS_SUCCESS : GGML_STATUS_FAILED;
    }
    float* dst = static_cast<float*>(node->data);
    c->stats.offloaded_ops++; c->stats.device_jobs++;
    for (int64_t m = 0; m < M; m++)
        for (int64_t n = 0; n < N; n++) {
            const int8_t v = c->out[static_cast<size_t>(m * N + n)];
            if (v > -128 && v < 127) { dst[m * N + n] = static_cast<float>(v); c->stats.offloaded_elements++; } // not at a limit: exact
            else { dst[m * N + n] = exact_dot(src0, src1, m, n); c->stats.clipped_elements++; }                 // may be clipped: redo
        }
    return GGML_STATUS_SUCCESS;
}

ggml_status graph_compute(ggml_backend_t backend, ggml_cgraph* g)
{
    auto* c = static_cast<context*>(backend->context);
    for (int i = 0; i < ggml_graph_n_nodes(g); i++) {
        ggml_tensor* node = ggml_graph_node(g, i);
        switch (node->op) {
        case GGML_OP_MUL_MAT: {
            const ggml_status s = matmul(c, node);
            if (s != GGML_STATUS_SUCCESS) return s;
            break;
        }
        case GGML_OP_NONE: case GGML_OP_RESHAPE: case GGML_OP_VIEW: case GGML_OP_PERMUTE: case GGML_OP_TRANSPOSE:
            break;
        default:
            return GGML_STATUS_FAILED; // supports_op never claims anything else
        }
    }
    return GGML_STATUS_SUCCESS;
}

ggml_backend_i backend_iface = {
    /* .get_name            = */ backend_name,
    /* .free                = */ backend_free,
    /* .set_tensor_async    = */ nullptr, /* .get_tensor_async = */ nullptr, /* .set_tensor_2d_async = */ nullptr, /* .get_tensor_2d_async = */ nullptr,
    /* .cpy_tensor_async    = */ nullptr, /* .synchronize = */ nullptr,
    /* .graph_plan_create   = */ nullptr, /* .graph_plan_free = */ nullptr, /* .graph_plan_update = */ nullptr, /* .graph_plan_compute = */ nullptr,
    /* .graph_compute       = */ graph_compute,
    /* .event_record        = */ nullptr, /* .event_wait = */ nullptr, /* .graph_optimize = */ nullptr,
};

ggml_guid_t guid()
{
    static ggml_guid g = { 0x71, 0x63, 0x65, 0x6c, 0x2d, 0x67, 0x67, 0x6d, 0x6c, 0x2d, 0x69, 0x38, 0x67, 0x65, 0x6d, 0x6d };
    return &g;
}

// ---- device ----

const char* dev_name(ggml_backend_dev_t) { return "qcel"; }
const char* dev_description(ggml_backend_dev_t) { return "qcel INT8 GEMM accelerator"; }
void dev_memory(ggml_backend_dev_t, size_t* f, size_t* t) { *f = 0; *t = 0; }
enum ggml_backend_dev_type dev_type(ggml_backend_dev_t) { return GGML_BACKEND_DEVICE_TYPE_ACCEL; }
void dev_props(ggml_backend_dev_t dev, ggml_backend_dev_props* p)
{
    p->name = dev_name(dev); p->description = dev_description(dev); p->type = dev_type(dev);
    dev_memory(dev, &p->memory_free, &p->memory_total);
    p->caps = { false, false, true, false, true, false };
}
ggml_backend_t dev_init(ggml_backend_dev_t, const char*) { return nullptr; } // made with qcel_ggml_backend_init, which needs the device handle
ggml_backend_buffer_type_t dev_buft(ggml_backend_dev_t) { return ggml_backend_cpu_buffer_type(); }
bool dev_supports_buft(ggml_backend_dev_t, ggml_backend_buffer_type_t buft) { return ggml_backend_buft_is_host(buft); }

bool dev_supports_op(ggml_backend_dev_t, const ggml_tensor* op)
{
    switch (op->op) {
    case GGML_OP_NONE: case GGML_OP_RESHAPE: case GGML_OP_VIEW: case GGML_OP_PERMUTE: case GGML_OP_TRANSPOSE:
        return true;
    case GGML_OP_MUL_MAT: {
        const ggml_tensor* a = op->src[0];
        const ggml_tensor* b = op->src[1];
        return a->type == GGML_TYPE_F32 && b->type == GGML_TYPE_F32 && op->type == GGML_TYPE_F32 && ggml_is_matrix(a) && ggml_is_matrix(b) &&
               ggml_is_contiguous(a) && ggml_is_contiguous(b) && a->ne[0] == b->ne[0];
    }
    default:
        return false;
    }
}

const ggml_backend_device_i device_iface = {
    dev_name, dev_description, dev_memory, dev_type, dev_props, dev_init, dev_buft, nullptr, nullptr, dev_supports_op, dev_supports_buft,
    nullptr, nullptr, nullptr, nullptr,
};

ggml_backend_reg_t reg();

ggml_backend_dev_t device()
{
    static ggml_backend_device d = { device_iface, reg(), nullptr };
    return &d;
}

const char* reg_name(ggml_backend_reg_t) { return "qcel"; }
size_t reg_count(ggml_backend_reg_t) { return 1; }
ggml_backend_dev_t reg_dev(ggml_backend_reg_t, size_t) { return device(); }
void* reg_proc(ggml_backend_reg_t, const char*) { return nullptr; }

ggml_backend_reg_t reg()
{
    static ggml_backend_reg r = { GGML_BACKEND_API_VERSION, { reg_name, reg_count, reg_dev, reg_proc }, nullptr };
    return &r;
}

} // namespace

extern "C" {

ggml_backend_t qcel_ggml_backend_init(const qcel_ggml_dev* dev)
{
    if (!dev || !dev->gemm || dev->max_dim == 0) return nullptr;
    auto c = std::make_unique<context>();
    c->dev = *dev;
    c->cpu = ggml_backend_cpu_init();
    if (!c->cpu) return nullptr;
    return new ggml_backend{ guid(), backend_iface, device(), c.release() };
}

int ggml_backend_is_qcel(ggml_backend_t backend) { return backend && ggml_guid_matches(backend->guid, guid()); }

void qcel_ggml_stats_get(ggml_backend_t backend, qcel_ggml_stats* out)
{
    std::memset(out, 0, sizeof *out);
    if (ggml_backend_is_qcel(backend)) *out = static_cast<context*>(backend->context)->stats;
}

} // extern "C"
