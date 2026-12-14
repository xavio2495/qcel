// The shared GEMM device under two threads: each thread runs products whose results differ (16 and 64 in every cell), and every
// result must be its own thread's. Without the device's lock one thread's input overwrites the other's and a result is swapped.
// Prints counts only.
#include <pthread.h>

#include <cstdio>
#include <cstring>

#include "../../lib/qcel_gemm_qnx.h"
#include "../../lib/include/qcel/qcel.h"

static constexpr unsigned kRounds = 1500, kDim = 16;
static qcel_gemm_dev g_dev;

struct arg { int8_t v; int expect; unsigned wrong, errors; };

static void* run(void* p)
{
    auto* a = static_cast<arg*>(p);
    static_assert(kDim * kDim <= 4096, "operand size");
    int8_t in[kDim * kDim], wt[kDim * kDim], out[kDim * kDim];
    std::memset(in, a->v, sizeof in);
    std::memset(wt, a->v, sizeof wt);
    for (unsigned r = 0; r < kRounds; r++) {
        std::memset(out, 0, sizeof out);
        if (g_dev.gemm(g_dev.ctx, kDim, kDim, kDim, in, wt, out) != 0) { a->errors++; continue; }
        for (unsigned i = 0; i < kDim * kDim; i++) if (out[i] != a->expect) { a->wrong++; break; }
    }
    return nullptr;
}

int main()
{
    int fd;
    if (qcel_open("/dev/qcel/0", &fd) || qcel_gemm_qnx_open(fd, &g_dev)) { std::printf("N9 setup: FAIL\n"); return 2; }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    arg a{1, 16, 0, 0}, b{2, 64, 0, 0};
    pthread_t ta, tb;
    if (pthread_create(&ta, nullptr, run, &a) || pthread_create(&tb, nullptr, run, &b)) { std::printf("N9 setup: FAIL threads\n"); return 2; }
    pthread_join(ta, nullptr);
    pthread_join(tb, nullptr);
    std::printf("N9 gemm threads: %u + %u products, %u + %u wrong, %u + %u refused\n", kRounds, kRounds, a.wrong, b.wrong, a.errors, b.errors);
    bool ok = a.wrong == 0 && b.wrong == 0 && a.errors == 0 && b.errors == 0;
    std::printf("N9 gemm threads: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
