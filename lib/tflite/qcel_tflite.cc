// TFLite delegate for the qcel accelerator. See qcel_tflite.h for what is offloaded and why.
#include "qcel_tflite.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <vector>

#include "tensorflow/lite/builtin_ops.h"
#include "tensorflow/lite/c/builtin_op_data.h"
#include "tensorflow/lite/delegates/utils/simple_delegate.h"
#include "tensorflow/lite/kernels/kernel_util.h"

namespace {

struct state {
    qcel_gemm_dev dev;
    qcel_tflite_stats stats{};
};

const TfLiteTensor* tensor_at(const TfLiteContext* c, int idx) { return (idx >= 0 && idx < static_cast<int>(c->tensors_size)) ? &c->tensors[idx] : nullptr; }

bool single_scale_affine(const TfLiteTensor* t)
{
    if (t->quantization.type != kTfLiteAffineQuantization || !t->quantization.params) return false;
    const auto* q = static_cast<const TfLiteAffineQuantization*>(t->quantization.params);
    return q->scale && q->zero_point && q->scale->size == 1 && q->zero_point->size == 1;
}

// One FULLY_CONNECTED node, resolved once when the graph is prepared.
struct fc_node {
    int in = -1, out = -1;
    int64_t m = 0, k = 0, n = 0;
    std::vector<int8_t> w_nk;  // filter as TFLite has it: n rows of k
    std::vector<int8_t> w_kn;  // the same, transposed for the device
    std::vector<int32_t> bias; // empty: no bias
    int32_t in_offset = 0, out_offset = 0, act_min = 0, act_max = 0;
    double scale = 0.0;        // in_scale * filter_scale / out_scale, as TFLite's reference kernel computes it
    std::vector<int8_t> dev_in, dev_out;
};

class kernel : public tflite::SimpleDelegateKernelInterface {
public:
    explicit kernel(state* s) : st_(s) {}

    TfLiteStatus Init(TfLiteContext* context, const TfLiteDelegateParams* params) override
    {
        if (!params || !params->nodes_to_replace) return kTfLiteDelegateError;
        for (int i = 0; i < params->nodes_to_replace->size; i++) {
            TfLiteNode* node = nullptr;
            TfLiteRegistration* reg = nullptr;
            if (context->GetNodeAndRegistration(context, params->nodes_to_replace->data[i], &node, &reg) != kTfLiteOk) return kTfLiteDelegateError;
            fc_node f;
            if (build(context, node, &f) != kTfLiteOk) return kTfLiteDelegateError;
            nodes_.push_back(std::move(f));
        }
        // tensors that live only inside this partition get their own memory
        std::map<int, bool> external;
        for (int i = 0; i < params->input_tensors->size; i++) external[params->input_tensors->data[i]] = true;
        for (int i = 0; i < params->output_tensors->size; i++) external[params->output_tensors->data[i]] = true;
        for (const auto& f : nodes_) {
            for (int idx : { f.in, f.out }) {
                const TfLiteTensor* t = tensor_at(context, idx);
                if (!t || external.count(idx) || internal_.count(idx)) continue;
                internal_[idx].resize(static_cast<size_t>(tflite::NumElements(t)));
            }
        }
        st_->stats.delegated_nodes += nodes_.size();
        return kTfLiteOk;
    }

    TfLiteStatus Prepare(TfLiteContext*, TfLiteNode*) override { return kTfLiteOk; }

    TfLiteStatus Eval(TfLiteContext* context, TfLiteNode*) override
    {
        for (auto& f : nodes_) {
            const int8_t* in = data(context, f.in);
            int8_t* out = const_cast<int8_t*>(data(context, f.out));
            if (!in || !out) return kTfLiteError;
            run(f, in, out);
        }
        return kTfLiteOk;
    }

private:
    const int8_t* data(TfLiteContext* context, int idx)
    {
        auto it = internal_.find(idx);
        if (it != internal_.end()) return it->second.data();
        const TfLiteTensor* t = tensor_at(context, idx);
        return t ? t->data.int8 : nullptr;
    }

    static TfLiteStatus build(TfLiteContext* context, const TfLiteNode* node, fc_node* f)
    {
        const auto* p = static_cast<const TfLiteFullyConnectedParams*>(node->builtin_data);
        const TfLiteTensor* in = tensor_at(context, node->inputs->data[0]);
        const TfLiteTensor* w = tensor_at(context, node->inputs->data[1]);
        const TfLiteTensor* b = node->inputs->size > 2 ? tensor_at(context, node->inputs->data[2]) : nullptr;
        TfLiteTensor* out = &context->tensors[node->outputs->data[0]];
        if (!p || !in || !w || !out) return kTfLiteError;
        f->in = node->inputs->data[0];
        f->out = node->outputs->data[0];
        f->k = w->dims->data[1];
        f->n = w->dims->data[0];
        const int64_t total = tflite::NumElements(in);
        if (f->k <= 0 || f->n <= 0 || total % f->k != 0) return kTfLiteError;
        f->m = total / f->k;
        f->w_nk.assign(w->data.int8, w->data.int8 + f->n * f->k);
        f->w_kn.resize(f->w_nk.size());
        for (int64_t n = 0; n < f->n; n++)
            for (int64_t k = 0; k < f->k; k++) f->w_kn[static_cast<size_t>(k * f->n + n)] = f->w_nk[static_cast<size_t>(n * f->k + k)];
        if (b) f->bias.assign(b->data.i32, b->data.i32 + f->n);
        f->in_offset = -in->params.zero_point;
        f->out_offset = out->params.zero_point;
        f->scale = static_cast<double>(in->params.scale) * static_cast<double>(w->params.scale) / static_cast<double>(out->params.scale);
        if (!(f->scale > 0.0) || !std::isfinite(f->scale)) return kTfLiteError;
        if (tflite::CalculateActivationRangeQuantized(context, p->activation, out, &f->act_min, &f->act_max) != kTfLiteOk) return kTfLiteError;
        return kTfLiteOk;
    }

    // exact int32 accumulator of one output element on the host
    static int32_t host_acc(const fc_node& f, const int8_t* in, int64_t m, int64_t n)
    {
        int32_t acc = 0;
        for (int64_t k = 0; k < f.k; k++) acc += static_cast<int32_t>(f.w_nk[static_cast<size_t>(n * f.k + k)]) * (static_cast<int32_t>(in[m * f.k + k]) + f.in_offset);
        return acc;
    }

    // TFLite's reference int8 kernel: round to nearest, ties away from zero, in double. The result is clamped to int32 first, which
    // only matters where the kernel itself would overflow.
    static int32_t requant(int32_t acc, double scale)
    {
        const double v = std::round(static_cast<double>(acc) * scale);
        return v >= 2147483647.0 ? std::numeric_limits<int32_t>::max() : v <= -2147483648.0 ? std::numeric_limits<int32_t>::min() : static_cast<int32_t>(v);
    }

    void run(fc_node& f, const int8_t* in, int8_t* out)
    {
        const qcel_gemm_dev& d = st_->dev;
        bool dev_ok = static_cast<uint64_t>(f.m) <= d.max_dim && static_cast<uint64_t>(f.n) <= d.max_dim && static_cast<uint64_t>(f.k) <= d.max_dim &&
                      static_cast<uint64_t>(f.m * f.k) <= d.max_tensor_bytes && static_cast<uint64_t>(f.k * f.n) <= d.max_tensor_bytes &&
                      static_cast<uint64_t>(f.m * f.n) <= d.max_tensor_bytes;
        if (dev_ok) {
            f.dev_in.resize(static_cast<size_t>(f.m * f.k));
            f.dev_out.resize(static_cast<size_t>(f.m * f.n));
            for (int64_t i = 0; i < f.m * f.k; i++) {
                const int32_t v = static_cast<int32_t>(in[i]) + f.in_offset; // what TFLite multiplies; the device takes int8 only
                if (v < -128 || v > 127) { dev_ok = false; break; }
                f.dev_in[static_cast<size_t>(i)] = static_cast<int8_t>(v);
            }
        }
        if (dev_ok && d.gemm(d.ctx, static_cast<uint32_t>(f.m), static_cast<uint32_t>(f.n), static_cast<uint32_t>(f.k), f.dev_in.data(), f.w_kn.data(), f.dev_out.data()) != 0)
            dev_ok = false;
        if (dev_ok) st_->stats.device_evals++; else st_->stats.host_evals++;

        for (int64_t m = 0; m < f.m; m++)
            for (int64_t n = 0; n < f.n; n++) {
                int32_t acc;
                if (dev_ok) {
                    const int8_t v = f.dev_out[static_cast<size_t>(m * f.n + n)];
                    if (v > -128 && v < 127) { acc = v; st_->stats.device_elements++; } // not at a limit: exact
                    else { acc = host_acc(f, in, m, n); st_->stats.clipped_elements++; } // may be clipped: redo
                } else {
                    acc = host_acc(f, in, m, n);
                }
                if (!f.bias.empty()) acc += f.bias[static_cast<size_t>(n)];
                acc = requant(acc, f.scale);
                acc += f.out_offset;
                acc = acc < f.act_min ? f.act_min : acc > f.act_max ? f.act_max : acc;
                out[m * f.n + n] = static_cast<int8_t>(acc);
            }
    }

    state* st_;
    std::vector<fc_node> nodes_;
    std::map<int, std::vector<int8_t>> internal_;
};

class delegate : public tflite::SimpleDelegateInterface {
public:
    explicit delegate(state* s) : st_(s) {}

    bool IsNodeSupportedByDelegate(const TfLiteRegistration* reg, const TfLiteNode* node, TfLiteContext* context) const override
    {
        if (!reg || reg->builtin_code != kTfLiteBuiltinFullyConnected || !node || !node->builtin_data) return false;
        if (node->inputs->size < 2 || node->inputs->size > 3 || node->outputs->size != 1) return false;
        const auto* p = static_cast<const TfLiteFullyConnectedParams*>(node->builtin_data);
        if (p->weights_format != kTfLiteFullyConnectedWeightsFormatDefault || p->asymmetric_quantize_inputs) return false;
        const TfLiteTensor* in = tensor_at(context, node->inputs->data[0]);
        const TfLiteTensor* w = tensor_at(context, node->inputs->data[1]);
        const TfLiteTensor* out = tensor_at(context, node->outputs->data[0]);
        if (!in || !w || !out || in->type != kTfLiteInt8 || w->type != kTfLiteInt8 || out->type != kTfLiteInt8) return false;
        if (in->allocation_type == kTfLiteDynamic || out->allocation_type == kTfLiteDynamic || !in->dims || !w->dims) return false;
        if (w->allocation_type != kTfLiteMmapRo || w->dims->size != 2 || w->dims->data[0] <= 0 || w->dims->data[1] <= 0) return false;
        if (!single_scale_affine(in) || !single_scale_affine(w) || !single_scale_affine(out) || w->params.zero_point != 0) return false;
        if (tflite::NumElements(in) <= 0 || tflite::NumElements(in) % w->dims->data[1] != 0) return false;
        if (node->inputs->size == 3 && node->inputs->data[2] != kTfLiteOptionalTensor) {
            const TfLiteTensor* b = tensor_at(context, node->inputs->data[2]);
            if (!b || b->type != kTfLiteInt32 || b->allocation_type != kTfLiteMmapRo || tflite::NumElements(b) != w->dims->data[0]) return false;
        }
        return true;
    }
    TfLiteStatus Initialize(TfLiteContext*) override { return kTfLiteOk; }
    const char* Name() const override { return "qcel"; }
    std::unique_ptr<tflite::SimpleDelegateKernelInterface> CreateDelegateKernelInterface() override { return std::make_unique<kernel>(st_); }
    tflite::SimpleDelegateInterface::Options DelegateOptions() const override { return {}; }

private:
    state* st_;
};

} // namespace

struct qcel_tflite {
    state st;
    TfLiteDelegate* d = nullptr;
};

extern "C" {

qcel_tflite* qcel_tflite_create(const qcel_gemm_dev* dev)
{
    if (!dev || !dev->gemm || dev->max_dim == 0) return nullptr;
    auto h = std::make_unique<qcel_tflite>();
    h->st.dev = *dev;
    h->d = tflite::TfLiteDelegateFactory::CreateSimpleDelegate(std::make_unique<delegate>(&h->st));
    if (!h->d) return nullptr;
    return h.release();
}

TfLiteDelegate* qcel_tflite_delegate(qcel_tflite* h) { return h ? h->d : nullptr; }

void qcel_tflite_stats_get(const qcel_tflite* h, qcel_tflite_stats* out)
{
    std::memset(out, 0, sizeof *out);
    if (h) *out = h->st.stats;
}

void qcel_tflite_destroy(qcel_tflite* h)
{
    if (!h) return;
    tflite::TfLiteDelegateFactory::DeleteSimpleDelegate(h->d);
    delete h;
}

} // extern "C"
