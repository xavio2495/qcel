// A toy quantised network for TFLite, shared by the host test and the guest check: FC(relu) -> TANH -> FC -> FC, all int8, built
// straight into a flatbuffer so no converter is needed. The TANH is a node the delegate must leave to TFLite.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

#include "tensorflow/compiler/mlir/lite/schema/schema_generated.h"
#include "tensorflow/lite/builtin_ops.h"
#include "tensorflow/lite/core/interpreter_builder.h"
#include "tensorflow/lite/interpreter.h"
#include "tensorflow/lite/kernels/register.h"
#include "tensorflow/lite/kernels/register_ref.h"
#include "tensorflow/lite/model_builder.h"

namespace tflite_toy {

constexpr int K = 16, H = 16, M = 8, OUT = 4;

// mode 0: small values (accumulators stay inside the device's range); 1: input zero point 127, so input - zero point does not fit
// int8 (the delegate must compute those nodes on the host); 2: large values, so many accumulators saturate on the device.
inline std::vector<uint8_t> build(unsigned seed, int mode, std::vector<int8_t>* input)
{
    std::mt19937 rng(seed);
    auto pick = [&](int lo, int hi) { return static_cast<int>(lo + static_cast<int>(rng() % static_cast<unsigned>(hi - lo + 1))); };
    const int wr = mode == 2 ? 100 : 2, xr = mode == 2 ? 100 : 8;
    const int zi = mode == 1 ? 127 : -3;

    auto model = std::make_unique<tflite::ModelT>();
    model->version = 3;
    model->description = "qcel toy";
    auto add_buffer = [&](const void* p, size_t n) {
        auto b = std::make_unique<tflite::BufferT>();
        b->data.assign(static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
        model->buffers.push_back(std::move(b));
        return static_cast<uint32_t>(model->buffers.size() - 1);
    };
    add_buffer(nullptr, 0); // buffer 0 is the empty one by convention
    auto sg = std::make_unique<tflite::SubGraphT>();
    auto add_tensor = [&](const char* name, tflite::TensorType type, std::vector<int> shape, uint32_t buffer, float scale, int64_t zp) {
        auto t = std::make_unique<tflite::TensorT>();
        t->name = name; t->type = type; t->shape = std::move(shape); t->buffer = buffer;
        t->quantization = std::make_unique<tflite::QuantizationParametersT>();
        t->quantization->scale = { scale }; t->quantization->zero_point = { zp };
        sg->tensors.push_back(std::move(t));
        return static_cast<int>(sg->tensors.size() - 1);
    };
    auto weights = [&](int rows, int cols, int range) {
        std::vector<int8_t> w(static_cast<size_t>(rows * cols));
        for (auto& v : w) v = static_cast<int8_t>(pick(-range, range));
        return w;
    };
    auto bias = [&](int n, int range) {
        std::vector<int32_t> b(static_cast<size_t>(n));
        for (auto& v : b) v = pick(-range, range);
        return b;
    };
    auto add_fc = [&](int in, int out_features, int in_features, float in_scale, float w_scale, float out_scale, int out_zp, tflite::ActivationFunctionType act) {
        auto w = weights(out_features, in_features, wr);
        auto b = bias(out_features, 50);
        const int wt = add_tensor("w", tflite::TensorType_INT8, { out_features, in_features }, add_buffer(w.data(), w.size()), w_scale, 0);
        const int bt = add_tensor("b", tflite::TensorType_INT32, { out_features }, add_buffer(b.data(), b.size() * 4), in_scale * w_scale, 0);
        const int ot = add_tensor("o", tflite::TensorType_INT8, { M, out_features }, 0, out_scale, out_zp);
        auto op = std::make_unique<tflite::OperatorT>();
        op->opcode_index = 0; op->inputs = { in, wt, bt }; op->outputs = { ot };
        tflite::FullyConnectedOptionsT fo;
        fo.fused_activation_function = act;
        op->builtin_options.Set(fo);
        sg->operators.push_back(std::move(op));
        return ot;
    };

    auto fc = std::make_unique<tflite::OperatorCodeT>();
    fc->builtin_code = tflite::BuiltinOperator_FULLY_CONNECTED; fc->deprecated_builtin_code = 9; fc->version = 4;
    auto th = std::make_unique<tflite::OperatorCodeT>();
    th->builtin_code = tflite::BuiltinOperator_TANH; th->deprecated_builtin_code = 28; th->version = 2;
    model->operator_codes.push_back(std::move(fc));
    model->operator_codes.push_back(std::move(th));

    const int in = add_tensor("x", tflite::TensorType_INT8, { M, K }, 0, 0.1f, zi);
    const int h1 = add_fc(in, H, K, 0.1f, 0.05f, 0.2f, 0, tflite::ActivationFunctionType_RELU);
    const int t1 = add_tensor("t", tflite::TensorType_INT8, { M, H }, 0, 1.0f / 128.0f, 0);
    {
        auto op = std::make_unique<tflite::OperatorT>();
        op->opcode_index = 1; op->inputs = { h1 }; op->outputs = { t1 };
        sg->operators.push_back(std::move(op));
    }
    const int h2 = add_fc(t1, H, H, 1.0f / 128.0f, 0.05f, 0.4f, 0, tflite::ActivationFunctionType_NONE);
    const int y = add_fc(h2, OUT, H, 0.4f, 0.05f, 0.5f, 0, tflite::ActivationFunctionType_NONE);
    sg->inputs = { in };
    sg->outputs = { y };
    model->subgraphs.push_back(std::move(sg));

    input->resize(static_cast<size_t>(M * K));
    for (auto& v : *input) v = static_cast<int8_t>(pick(-xr, xr));
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(tflite::Model::Pack(fbb, model.get()), tflite::ModelIdentifier());
    return std::vector<uint8_t>(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
}

struct result {
    std::vector<int8_t> out;
    int delegated_partitions = 0; // delegate kernels in the final plan
    int cpu_nodes = 0;            // nodes TFLite still runs itself
    bool ok = false;
};

// delegate may be null: TFLite's own kernels only. ref selects TFLite's reference kernels, whose int8 arithmetic is the definition
// the delegate follows; the default (optimized) kernels may round a tie differently on some CPUs.
inline result run(const std::vector<uint8_t>& buf, const std::vector<int8_t>& input, TfLiteDelegate* delegate, bool ref)
{
    result r;
    auto model = tflite::FlatBufferModel::BuildFromBuffer(reinterpret_cast<const char*>(buf.data()), buf.size());
    if (!model) return r;
    tflite::ops::builtin::BuiltinOpResolverWithoutDefaultDelegates opt;
    tflite::ops::builtin::BuiltinRefOpResolver refr;
    const tflite::OpResolver& resolver = ref ? static_cast<const tflite::OpResolver&>(refr) : static_cast<const tflite::OpResolver&>(opt);
    std::unique_ptr<tflite::Interpreter> interp;
    tflite::InterpreterBuilder(*model, resolver)(&interp);
    if (!interp) return r;
    if (delegate && interp->ModifyGraphWithDelegate(delegate) != kTfLiteOk) return r;
    if (interp->AllocateTensors() != kTfLiteOk) return r;
    for (int idx : interp->execution_plan()) {
        const auto* reg = &interp->node_and_registration(idx)->second;
        if (reg->builtin_code == kTfLiteBuiltinDelegate) r.delegated_partitions++; else r.cpu_nodes++;
    }
    std::memcpy(interp->typed_input_tensor<int8_t>(0), input.data(), input.size());
    if (interp->Invoke() != kTfLiteOk) return r;
    const int8_t* o = interp->typed_output_tensor<int8_t>(0);
    r.out.assign(o, o + M * OUT);
    r.ok = true;
    return r;
}

} // namespace tflite_toy
