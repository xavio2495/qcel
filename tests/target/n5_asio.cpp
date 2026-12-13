// N5: an Asio example that waits on job completion. N RELU jobs run through the driver, a few in flight at once; every
// completion arrives through io_context, exactly once, and every output is checked. Prints counts only.
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <map>

#include "../../lib/asio/qcel_asio_qnx.hpp"

static constexpr unsigned kJobs = 2000, kInFlight = 8, kSlots = 16, kLen = 256;

int main()
{
    int fd, in_fd, out_fd;
    uint32_t in_id, out_id;
    if (qcel_open("/dev/qcel/0", &fd)) { std::printf("N5 setup: FAIL open\n"); return 2; }
    in_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    out_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (in_fd < 0 || out_fd < 0 || ftruncate(in_fd, 4096) || ftruncate(out_fd, 4096)) return 2;
    auto* in = static_cast<int8_t*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, in_fd, 0));
    auto* out = static_cast<int8_t*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, out_fd, 0));
    if (in == MAP_FAILED || out == MAP_FAILED || qcel_import(fd, in_fd, 4096, &in_id) || qcel_import(fd, out_fd, 4096, &out_id)) {
        std::printf("N5 setup: FAIL import\n");
        return 2;
    }

    asio::io_context io;
    qcel_asio::qnx_backend backend(fd);
    if (!backend.ok()) { std::printf("N5 setup: FAIL completion events\n"); return 2; }
    qcel_asio::completion_service<qcel_asio::qnx_backend> service(io, backend);

    unsigned launched = 0, completions = 0, errors = 0, wrong = 0, bad_status = 0;
    std::map<std::uint64_t, unsigned> seen;
    std::function<void()> launch = [&] {
        if (launched >= kJobs) return;
        unsigned slot = launched % kSlots, k = launched++;
        for (unsigned i = 0; i < kLen; i++) in[slot * kLen + i] = static_cast<int8_t>((k * 31 + i * 7) & 0xff);
        std::memset(&out[slot * kLen], 0x55, kLen);
        qcel_submit_t r;
        std::memset(&r, 0, sizeof r);
        r.op = QCEL_OP_RELU_INT8;
        r.in.buf_id = in_id; r.in.off = slot * kLen; r.in.len = kLen;
        r.out.buf_id = out_id; r.out.off = slot * kLen; r.out.len = kLen;
        if (qcel_submit(fd, &r)) { errors++; return; }
        const std::uint64_t id = r.job_id;
        service.async_wait(id, [&, id, slot](std::error_code ec, qcel_asio::job_result res) {
            if (ec) errors++;
            else {
                seen[id]++;
                if (res.status != QCEL_E_OK) bad_status++;
                for (unsigned i = 0; i < kLen; i++) {
                    int8_t v = in[slot * kLen + i];
                    if (out[slot * kLen + i] != (v > 0 ? v : 0)) { wrong++; break; }
                }
            }
            completions++;
            launch();
        });
    };
    for (unsigned i = 0; i < kInFlight; i++) launch();
    io.run();

    unsigned twice = 0;
    for (auto& kv : seen) if (kv.second != 1) twice++;
    bool ok = completions == kJobs && seen.size() == kJobs && twice == 0 && errors == 0 && wrong == 0 && bad_status == 0;
    std::printf("N5 asio: %s jobs %u completions %u distinct %zu more_than_once %u errors %u wrong %u bad_status %u\n", ok ? "PASS" : "FAIL",
                kJobs, completions, seen.size(), twice, errors, wrong, bad_status);
    return ok ? 0 : 1;
}
