// N5: an Asio example that waits on job completion. N RELU jobs run through the driver, a few in flight at once; every
// completion arrives through io_context, exactly once, and every output is checked. Prints counts only.
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <vector>

#include "../../lib/asio/qcel_asio_qnx.hpp"

static constexpr unsigned kJobs = 2000, kInFlight = 8, kSlots = 16, kLen = 256;

// One line per phase, written at once: a program that dies mid-run still shows where it stopped.
static void phase(const char* what, unsigned a = 0, unsigned b = 0)
{
    std::printf("N5 phase: %s %u %u\n", what, a, b);
    std::fflush(stdout);
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    int fd, in_fd, out_fd;
    uint32_t in_id, out_id;
    if (qcel_open("/dev/qcel/0", &fd)) { std::printf("N5 setup: FAIL open\n"); return 2; }
    phase("opened");
    in_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    out_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (in_fd < 0 || out_fd < 0 || ftruncate(in_fd, 4096) || ftruncate(out_fd, 4096)) { std::printf("N5 setup: FAIL shared memory\n"); return 2; }
    auto* in = static_cast<int8_t*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, in_fd, 0));
    auto* out = static_cast<int8_t*>(mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, out_fd, 0));
    if (in == MAP_FAILED || out == MAP_FAILED || qcel_import(fd, in_fd, 4096, &in_id) || qcel_import(fd, out_fd, 4096, &out_id)) {
        std::printf("N5 setup: FAIL import\n");
        return 2;
    }
    phase("imported", in_id, out_id);

    asio::io_context io;
    qcel_asio::qnx_backend backend(fd);
    if (!backend.ok()) { std::printf("N5 setup: FAIL completion events\n"); return 2; }
    qcel_asio::completion_service<qcel_asio::qnx_backend> service(io, backend);
    phase("service ready");

    unsigned launched = 0, completions = 0, errors = 0, wrong = 0, bad_status = 0;
    unsigned wrong_unwritten = 0, wrong_other_job = 0, wrong_other = 0, slot_taken = 0;
    std::vector<unsigned> late;
    unsigned slot_owner[kSlots];
    for (auto& o : slot_owner) o = ~0u;
    // a slot's buffers go back to the free list only after the job's handler has run: completions carry no ordering guarantee
    std::vector<unsigned> free_slots;
    for (unsigned i = kSlots; i-- > 0;) free_slots.push_back(i);
    std::map<std::uint64_t, unsigned> seen, index_of;
    std::function<void()> launch = [&] {
        if (launched >= kJobs || free_slots.empty()) return;
        unsigned slot = free_slots.back(), k = launched++;
        free_slots.pop_back();
        if (slot_owner[slot] != ~0u && slot_owner[slot] != kJobs) slot_taken++; // a slot still owned by a job whose handler has not run
        slot_owner[slot] = k; // which launch the slot's data belongs to
        for (unsigned i = 0; i < kLen; i++) in[slot * kLen + i] = static_cast<int8_t>((k * 31 + i * 7) & 0xff);
        std::memset(&out[slot * kLen], 0x55, kLen);
        qcel_submit_t r;
        std::memset(&r, 0, sizeof r);
        r.op = QCEL_OP_RELU_INT8;
        r.in.buf_id = in_id; r.in.off = slot * kLen; r.in.len = kLen;
        r.out.buf_id = out_id; r.out.off = slot * kLen; r.out.len = kLen;
        if (qcel_submit(fd, &r)) { errors++; return; }
        const std::uint64_t id = r.job_id;
        index_of[id] = k;
        service.async_wait(id, [&, id, slot](std::error_code ec, qcel_asio::job_result res) {
            if (ec) errors++;
            else {
                seen[id]++;
                if (res.status != QCEL_E_OK) bad_status++;
                const bool taken = slot_owner[slot] != index_of[id]; // a later job already took this slot's buffers
                if (taken) { slot_taken++; late.push_back(index_of[id]); }
                for (unsigned i = 0; i < kLen; i++) {
                    int8_t v = in[slot * kLen + i];
                    int8_t got = out[slot * kLen + i];
                    if (got != (v > 0 ? v : 0)) {
                        wrong++;
                        if (got == 0x55) wrong_unwritten++; else if (taken) wrong_other_job++; else wrong_other++;
                        std::printf("N5 wrong: job %u slot %u byte %u in %d got %d want %d slot_taken %d\n", index_of[id], slot, i, v, got, v > 0 ? v : 0, taken);
                        break;
                    }
                }
            }
            slot_owner[slot] = kJobs; // free: the handler is done with the buffers
            free_slots.push_back(slot);
            completions++;
            if (completions % 500 == 0) phase("completed", completions, kJobs);
            launch();
        });
    };
    for (unsigned i = 0; i < kInFlight; i++) launch();
    phase("submitted first", launched, kInFlight);
    io.run();
    phase("io finished", completions, kJobs);

    unsigned twice = 0;
    for (auto& kv : seen) if (kv.second != 1) twice++;
    bool ok = completions == kJobs && seen.size() == kJobs && twice == 0 && errors == 0 && wrong == 0 && bad_status == 0 && slot_taken == 0 && late.empty();
    std::printf("N5 asio: %s jobs %u completions %u distinct %zu more_than_once %u errors %u wrong %u bad_status %u\n", ok ? "PASS" : "FAIL",
                kJobs, completions, seen.size(), twice, errors, wrong, bad_status);
    if (wrong) std::printf("N5 wrong breakdown: output_still_unwritten %u slot_taken_by_later_job %u other %u; handlers_run_after_slot_reuse %u\n", wrong_unwritten, wrong_other_job, wrong_other, slot_taken);
    return ok ? 0 : 1;
}
