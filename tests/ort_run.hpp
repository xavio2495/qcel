// Runs the ort_toy model through ONNX Runtime, with or without the qcel execution provider (registered from a plugin library).
#pragma once

#include <string>
#include <vector>

#include "onnxruntime_cxx_api.h"
#include "ort_toy.hpp"

namespace ort_toy {

struct result {
    std::vector<int32_t> out;
    bool ok = false;
};

// ep_name empty: ORT's CPU provider only. Otherwise the registered provider with that name is appended.
inline result run(Ort::Env& env, const std::string& model, const std::vector<int8_t>& input, const std::string& ep_name)
{
    result r;
    try {
        Ort::SessionOptions so;
        so.SetIntraOpNumThreads(1);
        if (!ep_name.empty()) {
            std::vector<Ort::ConstEpDevice> picked;
            for (const auto& d : env.GetEpDevices())
                if (ep_name == d.EpName()) picked.push_back(d);
            if (picked.empty()) return r;
            so.AppendExecutionProvider_V2(env, picked, std::unordered_map<std::string, std::string>{});
        }
        Ort::Session session(env, model.data(), model.size(), so);
        Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        std::vector<int8_t> in = input;
        std::vector<int64_t> shape{M, K};
        Ort::Value x = Ort::Value::CreateTensor<int8_t>(mem, in.data(), in.size(), shape.data(), shape.size());
        const char* in_names[] = { "x" };
        const char* out_names[] = { "y" };
        auto outs = session.Run(Ort::RunOptions{nullptr}, in_names, &x, 1, out_names, 1);
        const int32_t* p = outs[0].GetTensorData<int32_t>();
        r.out.assign(p, p + M * OUT);
        r.ok = true;
    } catch (const Ort::Exception&) {
        r.ok = false;
    }
    return r;
}

} // namespace ort_toy
