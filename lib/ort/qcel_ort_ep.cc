// ONNX Runtime execution provider for the qcel accelerator. See qcel_ort_ep.h for what is offloaded and why.
#define ORT_API_MANUAL_INIT
#include "onnxruntime_cxx_api.h"
#undef ORT_API_MANUAL_INIT

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "qcel_ort_ep.h"

namespace {

const char kEpName[] = "qcel";

// ---- shared state: the device and the counters, process-wide ----
std::mutex g_mu;
qcel_gemm_dev g_dev;
bool g_have_dev = false;
std::atomic<uint64_t> c_seen{0}, c_claimed{0}, c_dev{0}, c_host{0}, c_clipped{0}, c_dev_elems{0};

struct ApiPtrs { const OrtApi* ort; const OrtEpApi* ep; };
ApiPtrs g_api{};

OrtStatus* fail(const char* msg, OrtErrorCode code = ORT_EP_FAIL) { return g_api.ort->CreateStatus(code, msg); }

// A MatMulInteger node this provider can take: int8 A [M,K], int8 B [K,N], optional scalar int8 zero points, static shapes.
bool tensor_info(Ort::ConstValueInfo v, ONNXTensorElementDataType* type, std::vector<int64_t>* shape)
{
    if (!v) return false;
    auto ti = v.TypeInfo();
    if (ti.GetONNXType() != ONNX_TYPE_TENSOR) return false;
    auto ts = ti.GetTensorTypeAndShapeInfo();
    *type = ts.GetElementType();
    *shape = ts.GetShape();
    return true;
}

bool supported(Ort::ConstNode node)
{
    if (node.GetOperatorType() != "MatMulInteger") return false;
    const std::string dom = node.GetDomain();
    if (!dom.empty() && dom != "ai.onnx") return false;
    c_seen++;
    std::vector<Ort::ConstValueInfo> in = node.GetInputs(), out = node.GetOutputs();
    if (in.size() < 2 || in.size() > 4 || out.size() != 1) return false;
    ONNXTensorElementDataType ta, tb, to;
    std::vector<int64_t> sa, sb, so;
    if (!tensor_info(in[0], &ta, &sa) || !tensor_info(in[1], &tb, &sb) || !tensor_info(out[0], &to, &so)) return false;
    if (ta != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8 || tb != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8 || to != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32) return false;
    if (sa.size() != 2 || sb.size() != 2 || sa[1] != sb[0]) return false;
    for (int64_t d : sa) if (d <= 0) return false;
    for (int64_t d : sb) if (d <= 0) return false;
    for (size_t i = 2; i < in.size(); i++) { // zero points: present ones must be int8 scalars
        ONNXTensorElementDataType tz;
        std::vector<int64_t> sz;
        if (!in[i]) return false; // an omitted optional input in the middle would shift the operand positions
        if (!tensor_info(in[i], &tz, &sz) || tz != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8) return false;
        int64_t n = 1;
        for (int64_t d : sz) n *= d;
        if (n != 1) return false; // per-row or per-column zero points are not claimed
    }
    return true;
}

// ---- the product ----
// out[m][n] = sum_k (A[m][k] - za) * (B[k][n] - zb), exactly, as int32
void host_product(const int8_t* a, const int8_t* b, int32_t za, int32_t zb, int64_t M, int64_t K, int64_t N, int32_t* out)
{
    for (int64_t m = 0; m < M; m++)
        for (int64_t n = 0; n < N; n++) {
            int64_t acc = 0;
            for (int64_t k = 0; k < K; k++) acc += static_cast<int64_t>(a[m * K + k] - za) * (b[k * N + n] - zb);
            out[m * N + n] = static_cast<int32_t>(acc); // as the CPU provider: int32 wraparound is outside the supported range
        }
}

bool shifted_fits(const int8_t* p, int64_t n, int32_t z, std::vector<int8_t>* dst)
{
    dst->resize(static_cast<size_t>(n));
    for (int64_t i = 0; i < n; i++) {
        const int32_t v = static_cast<int32_t>(p[i]) - z;
        if (v < -128 || v > 127) return false;
        (*dst)[static_cast<size_t>(i)] = static_cast<int8_t>(v);
    }
    return true;
}

OrtStatus* ORT_API_CALL Compute(OrtNodeComputeInfo*, void*, OrtKernelContext* kctx) noexcept
{
    try {
        Ort::KernelContext ctx(kctx);
        const size_t nin = ctx.GetInputCount();
        if (nin < 2 || nin > 4) return fail("MatMulInteger: unexpected input count");
        auto ia = ctx.GetInput(0), ib = ctx.GetInput(1);
        auto sa = ia.GetTensorTypeAndShapeInfo().GetShape(), sb = ib.GetTensorTypeAndShapeInfo().GetShape();
        if (sa.size() != 2 || sb.size() != 2 || sa[1] != sb[0]) return fail("MatMulInteger: shapes", ORT_INVALID_ARGUMENT);
        const int64_t M = sa[0], K = sa[1], N = sb[1];
        const int8_t* a = ia.GetTensorData<int8_t>();
        const int8_t* b = ib.GetTensorData<int8_t>();
        const int32_t za = nin > 2 ? ctx.GetInput(2).GetTensorData<int8_t>()[0] : 0;
        const int32_t zb = nin > 3 ? ctx.GetInput(3).GetTensorData<int8_t>()[0] : 0;
        auto out = ctx.GetOutput(0, std::vector<int64_t>{M, N});
        int32_t* dst = out.GetTensorMutableData<int32_t>();

        qcel_gemm_dev dev{};
        bool have;
        { std::lock_guard<std::mutex> l(g_mu); dev = g_dev; have = g_have_dev; }
        std::vector<int8_t> da, db;
        std::vector<int8_t> dout;
        bool on_dev = have && static_cast<uint64_t>(M) <= dev.max_dim && static_cast<uint64_t>(N) <= dev.max_dim && static_cast<uint64_t>(K) <= dev.max_dim &&
                      static_cast<uint64_t>(M * K) <= dev.max_tensor_bytes && static_cast<uint64_t>(K * N) <= dev.max_tensor_bytes &&
                      static_cast<uint64_t>(M * N) <= dev.max_tensor_bytes && shifted_fits(a, M * K, za, &da) && shifted_fits(b, K * N, zb, &db);
        if (on_dev) {
            dout.resize(static_cast<size_t>(M * N));
            on_dev = dev.gemm(dev.ctx, static_cast<uint32_t>(M), static_cast<uint32_t>(N), static_cast<uint32_t>(K), da.data(), db.data(), dout.data()) == 0;
        }
        if (!on_dev) {
            c_host++;
            host_product(a, b, za, zb, M, K, N, dst);
            return nullptr;
        }
        c_dev++;
        for (int64_t m = 0; m < M; m++)
            for (int64_t n = 0; n < N; n++) {
                const int8_t v = dout[static_cast<size_t>(m * N + n)];
                if (v > -128 && v < 127) { dst[m * N + n] = v; c_dev_elems++; } // not at a limit: exact
                else { // may be clipped: this element again on the host
                    int64_t acc = 0;
                    for (int64_t k = 0; k < K; k++) acc += static_cast<int64_t>(da[static_cast<size_t>(m * K + k)]) * db[static_cast<size_t>(k * N + n)];
                    dst[m * N + n] = static_cast<int32_t>(acc);
                    c_clipped++;
                }
            }
        return nullptr;
    } catch (const Ort::Exception& ex) {
        Ort::Status s(ex);
        return s.release();
    } catch (const std::exception& ex) {
        Ort::Status s(ex.what(), ORT_EP_FAIL);
        return s.release();
    }
}

OrtStatus* ORT_API_CALL CreateState(OrtNodeComputeInfo*, OrtNodeComputeContext*, void** state) noexcept { *state = nullptr; return nullptr; }
void ORT_API_CALL ReleaseState(OrtNodeComputeInfo*, void*) noexcept {}

struct ComputeInfo : OrtNodeComputeInfo {
    ComputeInfo() : OrtNodeComputeInfo{}
    {
        ort_version_supported = ORT_API_VERSION;
        CreateState = ::CreateState;
        this->Compute = ::Compute;
        ReleaseState = ::ReleaseState;
    }
};

// ---- the execution provider ----
struct Ep : OrtEp {
    Ep()
    {
        std::memset(static_cast<OrtEp*>(this), 0, sizeof(OrtEp));
        ort_version_supported = ORT_API_VERSION;
        GetName = GetNameImpl;
        GetCapability = GetCapabilityImpl;
        Compile = CompileImpl;
        ReleaseNodeComputeInfos = ReleaseNodeComputeInfosImpl;
    }

    static const char* ORT_API_CALL GetNameImpl(const OrtEp*) noexcept { return kEpName; }

    static OrtStatus* ORT_API_CALL GetCapabilityImpl(OrtEp*, const OrtGraph* g, OrtEpGraphSupportInfo* info) noexcept
    {
        try {
            Ort::ConstGraph graph{g};
            for (const auto& node : graph.GetNodes()) {
                if (!supported(node)) continue;
                // one fused group per node, so each product is its own compiled node
                const OrtNode* one[1] = { node };
                OrtNodeFusionOptions opt = {};
                opt.ort_version_supported = ORT_API_VERSION;
                opt.drop_constant_initializers = false; // the weights arrive as ordinary inputs
                Ort::Status st(g_api.ep->EpGraphSupportInfo_AddNodesToFuse(info, one, 1, &opt));
                if (!st.IsOK()) return st.release();
                c_claimed++;
            }
            return nullptr;
        } catch (const Ort::Exception& ex) { Ort::Status s(ex); return s.release(); }
        catch (const std::exception& ex) { Ort::Status s(ex.what(), ORT_EP_FAIL); return s.release(); }
    }

    static OrtStatus* ORT_API_CALL CompileImpl(OrtEp*, const OrtGraph**, const OrtNode**, size_t count, OrtNodeComputeInfo** infos, OrtNode** ep_context_nodes) noexcept
    {
        for (size_t i = 0; i < count; i++) {
            infos[i] = new (std::nothrow) ComputeInfo();
            if (!infos[i]) { for (size_t j = 0; j < i; j++) delete static_cast<ComputeInfo*>(infos[j]); return fail("out of memory"); }
            if (ep_context_nodes) ep_context_nodes[i] = nullptr;
        }
        return nullptr;
    }

    static void ORT_API_CALL ReleaseNodeComputeInfosImpl(OrtEp*, OrtNodeComputeInfo** infos, size_t n) noexcept
    {
        for (size_t i = 0; i < n; i++) delete static_cast<ComputeInfo*>(infos[i]);
    }
};

// ---- the factory ----
struct Factory : OrtEpFactory {
    explicit Factory(const char* registration_name) : name(registration_name)
    {
        std::memset(static_cast<OrtEpFactory*>(this), 0, sizeof(OrtEpFactory));
        ort_version_supported = ORT_API_VERSION;
        GetName = GetNameImpl;
        GetVendor = GetVendorImpl;
        GetVendorId = GetVendorIdImpl;
        GetVersion = GetVersionImpl;
        GetSupportedDevices = GetSupportedDevicesImpl;
        CreateEp = CreateEpImpl;
        ReleaseEp = ReleaseEpImpl;
        CreateAllocator = CreateAllocatorImpl;
        ReleaseAllocator = ReleaseAllocatorImpl;
        CreateDataTransfer = CreateDataTransferImpl;
        IsStreamAware = IsStreamAwareImpl;
        CreateSyncStreamForDevice = CreateSyncStreamImpl;
        GetNumCustomOpDomains = GetNumCustomOpDomainsImpl;
        GetCustomOpDomains = GetCustomOpDomainsImpl;
    }
    std::string name;

    static const char* ORT_API_CALL GetNameImpl(const OrtEpFactory* f) noexcept { return static_cast<const Factory*>(f)->name.c_str(); }
    static const char* ORT_API_CALL GetVendorImpl(const OrtEpFactory*) noexcept { return "qcel"; }
    static uint32_t ORT_API_CALL GetVendorIdImpl(const OrtEpFactory*) noexcept { return 0; }
    static const char* ORT_API_CALL GetVersionImpl(const OrtEpFactory*) noexcept { return "1.0.0"; }

    // The provider runs on the host CPU and talks to the accelerator itself, so it attaches to the CPU device.
    static OrtStatus* ORT_API_CALL GetSupportedDevicesImpl(OrtEpFactory* f, const OrtHardwareDevice* const* devices, size_t n,
                                                           OrtEpDevice** ep_devices, size_t max_ep_devices, size_t* num) noexcept
    {
        *num = 0;
        for (size_t i = 0; i < n && *num < max_ep_devices; i++) {
            if (g_api.ort->HardwareDevice_Type(devices[i]) != OrtHardwareDeviceType_CPU) continue;
            OrtEpDevice* d = nullptr;
            if (OrtStatus* st = g_api.ep->CreateEpDevice(f, devices[i], nullptr, nullptr, &d)) return st;
            ep_devices[(*num)++] = d;
        }
        return nullptr;
    }

    static OrtStatus* ORT_API_CALL CreateEpImpl(OrtEpFactory*, const OrtHardwareDevice* const*, const OrtKeyValuePairs* const*, size_t num_devices,
                                                const OrtSessionOptions*, const OrtLogger*, OrtEp** ep) noexcept
    {
        *ep = nullptr;
        if (num_devices != 1) return fail("the qcel provider takes exactly one device", ORT_INVALID_ARGUMENT);
        *ep = new (std::nothrow) Ep();
        return *ep ? nullptr : fail("out of memory");
    }
    static void ORT_API_CALL ReleaseEpImpl(OrtEpFactory*, OrtEp* ep) noexcept { delete static_cast<Ep*>(ep); }

    // nothing special: ORT's own CPU allocator, no data transfer, no streams, no custom operators
    static OrtStatus* ORT_API_CALL CreateAllocatorImpl(OrtEpFactory*, const OrtMemoryInfo*, const OrtKeyValuePairs*, OrtAllocator** a) noexcept { *a = nullptr; return nullptr; }
    static void ORT_API_CALL ReleaseAllocatorImpl(OrtEpFactory*, OrtAllocator*) noexcept {}
    static OrtStatus* ORT_API_CALL CreateDataTransferImpl(OrtEpFactory*, OrtDataTransferImpl** d) noexcept { *d = nullptr; return nullptr; }
    static bool ORT_API_CALL IsStreamAwareImpl(const OrtEpFactory*) noexcept { return false; }
    static OrtStatus* ORT_API_CALL CreateSyncStreamImpl(OrtEpFactory*, const OrtMemoryDevice*, const OrtKeyValuePairs*, OrtSyncStreamImpl** s) noexcept { *s = nullptr; return nullptr; }
    static OrtStatus* ORT_API_CALL GetNumCustomOpDomainsImpl(OrtEpFactory*, size_t* n) noexcept { *n = 0; return nullptr; }
    static OrtStatus* ORT_API_CALL GetCustomOpDomainsImpl(OrtEpFactory*, OrtCustomOpDomain**, size_t) noexcept { return nullptr; }
};

} // namespace

extern "C" {

__attribute__((visibility("default"))) OrtStatus* CreateEpFactories(const char* registration_name, const OrtApiBase* base, const OrtLogger*,
                                                                    OrtEpFactory** factories, size_t max_factories, size_t* num_factories)
{
    const OrtApi* api = base->GetApi(ORT_API_VERSION);
    *num_factories = 0;
    if (!api) return nullptr; // an ORT older than this provider: no factory is offered, so nothing can select it
    g_api = { api, api->GetEpApi() };
    Ort::InitApi(api);
    if (max_factories < 1) return api->CreateStatus(ORT_INVALID_ARGUMENT, "room for one factory is needed");
    factories[0] = new (std::nothrow) Factory(registration_name);
    if (!factories[0]) return api->CreateStatus(ORT_FAIL, "out of memory");
    *num_factories = 1;
    return nullptr;
}

__attribute__((visibility("default"))) OrtStatus* ReleaseEpFactory(OrtEpFactory* factory)
{
    delete static_cast<Factory*>(factory);
    return nullptr;
}

__attribute__((visibility("default"))) int qcel_ort_ep_set_device(const qcel_gemm_dev* dev)
{
    std::lock_guard<std::mutex> l(g_mu);
    if (!dev) { g_have_dev = false; return 0; }
    if (!dev->gemm || dev->max_dim == 0) return -1;
    g_dev = *dev;
    g_have_dev = true;
    return 0;
}

__attribute__((visibility("default"))) void qcel_ort_ep_get_stats(qcel_ort_stats* out)
{
    out->nodes_seen = c_seen; out->nodes_claimed = c_claimed; out->device_evals = c_dev; out->host_evals = c_host;
    out->clipped_elements = c_clipped; out->device_elements = c_dev_elems;
}

} // extern "C"
