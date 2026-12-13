// A toy quantised network for ONNX Runtime, shared by the host test and the guest check:
//   x(int8) -> MatMulInteger(w1, zero point) -> Clip(0..127) -> Cast(int8) -> MatMulInteger(w2) -> Clip -> Cast -> MatMulInteger(w3) -> int32
// The ModelProto is written straight in protobuf wire format, so no converter or Python is needed. The Clip and Cast nodes are ones the
// provider must leave to ORT's CPU provider.
#pragma once

#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace ort_toy {

constexpr int K = 16, H = 16, M = 8, OUT = 4;

struct pb {
    std::string s;
    void varint(uint64_t v) { while (v >= 0x80) { s += static_cast<char>(v | 0x80); v >>= 7; } s += static_cast<char>(v); }
    void tag(int field, int wire) { varint(static_cast<uint64_t>(field) << 3 | static_cast<uint64_t>(wire)); }
    void num(int field, int64_t v) { tag(field, 0); varint(static_cast<uint64_t>(v)); }
    void str(int field, const std::string& v) { tag(field, 2); varint(v.size()); s += v; }
    void msg(int field, const pb& m) { str(field, m.s); }
};

inline pb tensor(const std::string& name, int dtype, std::vector<int64_t> dims, const void* raw, size_t bytes)
{
    pb t;
    for (int64_t d : dims) t.num(1, d);
    t.num(2, dtype);
    t.str(8, name);
    t.str(9, std::string(static_cast<const char*>(raw), bytes));
    return t;
}

inline pb value_info(const std::string& name, int dtype, std::vector<int64_t> dims)
{
    pb shape;
    for (int64_t d : dims) { pb dim; dim.num(1, d); shape.msg(1, dim); }
    pb tt; tt.num(1, dtype); tt.msg(2, shape);
    pb type; type.msg(1, tt);
    pb v; v.str(1, name); v.msg(2, type);
    return v;
}

inline pb node(const std::string& op, std::vector<std::string> in, const std::string& out, const std::string& name, int cast_to = 0)
{
    pb n;
    for (auto& i : in) n.str(1, i);
    n.str(2, out); n.str(3, name); n.str(4, op);
    if (cast_to) { pb a; a.str(1, "to"); a.num(20, 2); a.num(3, cast_to); n.msg(5, a); }
    return n;
}

// mode 0: small values (products stay inside the device's range); 1: the input zero point is 127, so input - zero point does not fit
// int8 (the provider must compute those nodes on the host); 2: large values, so many products saturate on the device.
inline std::string build(unsigned seed, int mode, std::vector<int8_t>* input)
{
    std::mt19937 rng(seed);
    auto pick = [&](int lo, int hi) { return lo + static_cast<int>(rng() % static_cast<unsigned>(hi - lo + 1)); };
    const int wr = mode == 2 ? 100 : 2, xr = mode == 2 ? 100 : 8;
    const int8_t za = mode == 1 ? 127 : -3;
    auto weights = [&](int rows, int cols) { std::vector<int8_t> w(static_cast<size_t>(rows * cols)); for (auto& v : w) v = static_cast<int8_t>(pick(-wr, wr)); return w; };

    pb g;
    g.msg(1, node("MatMulInteger", { "x", "w1", "za" }, "t1", "mm1"));
    g.msg(1, node("Clip", { "t1", "lo", "hi" }, "c1", "clip1"));
    g.msg(1, node("Cast", { "c1" }, "q1", "cast1", 3));
    g.msg(1, node("MatMulInteger", { "q1", "w2" }, "t2", "mm2"));
    g.msg(1, node("Clip", { "t2", "lo", "hi" }, "c2", "clip2"));
    g.msg(1, node("Cast", { "c2" }, "q2", "cast2", 3));
    g.msg(1, node("MatMulInteger", { "q2", "w3" }, "y", "mm3"));
    g.str(2, "qcel toy");
    auto w1 = weights(K, H), w2 = weights(H, H), w3 = weights(H, OUT);
    const int32_t lo = 0, hi = 127;
    g.msg(5, tensor("w1", 3, { K, H }, w1.data(), w1.size()));
    g.msg(5, tensor("w2", 3, { H, H }, w2.data(), w2.size()));
    g.msg(5, tensor("w3", 3, { H, OUT }, w3.data(), w3.size()));
    g.msg(5, tensor("za", 3, {}, &za, 1));
    g.msg(5, tensor("lo", 6, {}, &lo, 4));
    g.msg(5, tensor("hi", 6, {}, &hi, 4));
    g.msg(11, value_info("x", 3, { M, K }));
    g.msg(12, value_info("y", 6, { M, OUT }));

    pb opset; opset.str(1, ""); opset.num(2, 13);
    pb m; m.num(1, 8); m.msg(8, opset); m.msg(7, g);

    input->resize(static_cast<size_t>(M * K));
    for (auto& v : *input) v = static_cast<int8_t>(pick(-xr, xr));
    return m.s;
}

} // namespace ort_toy
