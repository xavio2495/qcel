// The shared INT8 GEMM device on QNX: INT8 GEMM jobs through libqcel.
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <mutex>

#include "include/qcel/qcel.h"
#include "qcel_gemm_qnx.h"

namespace {

struct shared { int fd = -1; int8_t* mem = nullptr; uint32_t id = 0; };
constexpr size_t kBuf = 1u << 20;

struct state {
    std::mutex lock;   // the three buffers are shared: one product at a time from copy-in to copy-out
    int fd = -1;
    shared in, wt, out;
};

bool make(int dev_fd, shared& s)
{
    s.fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (s.fd < 0 || ftruncate(s.fd, static_cast<off_t>(kBuf)) != 0) return false;
    s.mem = static_cast<int8_t*>(mmap(nullptr, kBuf, PROT_READ | PROT_WRITE, MAP_SHARED, s.fd, 0));
    return s.mem != MAP_FAILED && qcel_import(dev_fd, s.fd, kBuf, &s.id) == 0;
}

int gemm(void* ctx, uint32_t m, uint32_t n, uint32_t k, const int8_t* in, const int8_t* wt, int8_t* out)
{
    auto* s = static_cast<state*>(ctx);
    std::lock_guard<std::mutex> hold(s->lock);
    if (static_cast<size_t>(m) * k > kBuf || static_cast<size_t>(k) * n > kBuf || static_cast<size_t>(m) * n > kBuf) return -1;
    std::memcpy(s->in.mem, in, static_cast<size_t>(m) * k);
    std::memcpy(s->wt.mem, wt, static_cast<size_t>(k) * n);
    qcel_submit_t r;
    std::memset(&r, 0, sizeof r);
    r.op = QCEL_OP_GEMM_INT8;
    r.in.buf_id = s->in.id; r.in.len = m * k;
    r.wt.buf_id = s->wt.id; r.wt.len = k * n;
    r.out.buf_id = s->out.id; r.out.len = m * n;
    r.dims[0] = m; r.dims[1] = n; r.dims[2] = k;
    if (qcel_submit(s->fd, &r) != 0) return -1; // refused (too big, over the cap, ...): the caller does it on the CPU
    qcel_wait_t w;
    if (qcel_wait(s->fd, r.job_id, &w) != 0 || w.status != QCEL_E_OK) return -1;
    std::memcpy(out, s->out.mem, static_cast<size_t>(m) * n);
    return 0;
}

} // namespace

extern "C" int qcel_gemm_qnx_open(int fd, qcel_gemm_dev* out)
{
    auto* s = new state;
    s->fd = fd;
    if (!make(fd, s->in) || !make(fd, s->wt) || !make(fd, s->out)) { delete s; return -1; }
    out->ctx = s; out->gemm = gemm; out->max_dim = 1024; out->max_tensor_bytes = kBuf;
    return 0;
}
