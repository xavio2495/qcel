// Host test of the Asio adapter against a simulated device: N jobs, N completions, each exactly once, through
// callbacks, std::future and a lost-event backend.
#include "../../lib/asio/qcel_asio.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <future>
#include <map>
#include <random>
#include <set>

#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

// A device that finishes submitted jobs on its own thread, in a shuffled order, raising one event per completion.
// With drop_events set it loses most events: the adapter's re-poll on every wake-up must still find every job.
class sim_backend {
public:
    explicit sim_backend(bool drop_events) : drop_(drop_events), worker_([this] { work(); }) {}
    ~sim_backend() { { std::lock_guard<std::mutex> l(mu_); quit_ = true; } cv_.notify_all(); worker_.join(); }

    std::uint64_t submit()
    {
        std::lock_guard<std::mutex> l(mu_);
        std::uint64_t id = ++next_;
        state_[id] = 1;
        queue_.push_back(id);
        cv_.notify_all();
        return id;
    }
    bool wait_event()
    {
        std::unique_lock<std::mutex> l(mu_);
        // a safety-net wake-up every few milliseconds, as the real backend has
        cv_.wait_for(l, std::chrono::milliseconds(5), [this] { return stop_ || events_ > 0; });
        if (stop_) return false;
        if (events_ > 0) events_--;
        return true;
    }
    void stop() { { std::lock_guard<std::mutex> l(mu_); stop_ = true; } cv_.notify_all(); }
    // While held, submitted jobs stay queued: a test can pin the state it checks instead of racing the device thread.
    void hold(bool h) { { std::lock_guard<std::mutex> l(mu_); hold_ = h; } cv_.notify_all(); }
    // Returns once the job has completed on the device (not yet reaped).
    void wait_done(std::uint64_t id)
    {
        std::unique_lock<std::mutex> l(mu_);
        cv_.wait(l, [&] { auto it = state_.find(id); return it != state_.end() && it->second == 3; });
    }
    int poll(std::uint64_t id, std::uint32_t* st)
    {
        std::lock_guard<std::mutex> l(mu_);
        auto it = state_.find(id);
        *st = it == state_.end() ? 0 : it->second;
        return 0;
    }
    int reap(std::uint64_t id, qcel_asio::job_result* out)
    {
        std::lock_guard<std::mutex> l(mu_);
        auto it = state_.find(id);
        if (it == state_.end() || it->second != 3) return -1;
        out->status = 0; out->cycles = id * 7; out->done_seq = ++reaped_;
        state_.erase(it);
        return 0;
    }

private:
    void work()
    {
        std::mt19937 rng(7);
        std::unique_lock<std::mutex> l(mu_);
        while (!quit_) {
            if (queue_.empty() || hold_) { cv_.wait(l, [this] { return quit_ || (!queue_.empty() && !hold_); }); continue; }
            std::size_t k = rng() % queue_.size();
            std::uint64_t id = queue_[k];
            queue_.erase(queue_.begin() + (std::ptrdiff_t)k);
            state_[id] = 3;
            if (!drop_ || rng() % 8 == 0) events_++;
            cv_.notify_all();
            l.unlock();
            if (rng() % 16 == 0) std::this_thread::yield();
            l.lock();
        }
    }
    bool drop_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::uint64_t> queue_;
    std::map<std::uint64_t, std::uint32_t> state_;
    std::uint64_t next_ = 0, reaped_ = 0;
    unsigned events_ = 0;
    bool stop_ = false, quit_ = false, hold_ = false;
    std::thread worker_;
};

static void run_callbacks(bool drop, unsigned n)
{
    asio::io_context io;
    sim_backend dev(drop);
    std::map<std::uint64_t, unsigned> seen;
    unsigned completions = 0, errors = 0, launched = 0;
    {
        qcel_asio::completion_service<sim_backend> svc(io, dev);
        // a chain: each completion submits the next job, up to n, with a few in flight at once
        std::function<void()> launch = [&] {
            if (launched >= n) return;
            launched++;
            std::uint64_t id = dev.submit();
            svc.async_wait(id, [&, id](std::error_code ec, qcel_asio::job_result r) {
                if (ec) errors++; else if (r.cycles == id * 7) seen[id]++;
                completions++;
                launch();
            });
        };
        for (unsigned i = 0; i < 4 && i < n; i++) launch();
        io.run();
        CHECK(svc.pending() == 0);
    }
    CHECK(errors == 0 && completions == n && seen.size() == n);
    for (auto& kv : seen) CHECK(kv.second == 1); // exactly once
    std::printf("asio: %u jobs, %u completions, each exactly once (%s events)\n", n, completions, drop ? "most lost" : "every");
}

int main()
{
    run_callbacks(false, 3000);
    run_callbacks(true, 1000);

    { // futures, a job that is already done when waited on, and an unknown job
        asio::io_context io;
        sim_backend dev(false);
        qcel_asio::completion_service<sim_backend> svc(io, dev);
        std::uint64_t a = dev.submit();
        dev.wait_done(a); // completed on the device before the wait is registered
        auto fa = svc.async_wait(a, asio::use_future);
        auto fu = svc.async_wait(999999, asio::use_future);
        std::thread runner([&] { io.run(); });
        CHECK(fa.get().cycles == a * 7);
        bool refused = false;
        try { fu.get(); } catch (const std::system_error& e) { refused = e.code() == std::errc::invalid_argument; }
        CHECK(refused);
        dev.hold(true); // b cannot complete until the test says so, so the second wait always meets a pending first one
        std::uint64_t b = dev.submit(); // a second wait on the same job is refused
        auto f1 = svc.async_wait(b, asio::use_future);
        auto f2 = svc.async_wait(b, asio::use_future);
        bool busy = false;
        try { f2.get(); } catch (const std::system_error& e) { busy = e.code() == std::errc::device_or_resource_busy; }
        CHECK(busy);
        dev.hold(false);
        CHECK(f1.get().cycles == b * 7);
        runner.join();
    }
    { // pending work at destruction completes with operation_canceled, not silently
        asio::io_context io;
        std::error_code got;
        {
            struct never { bool wait_event() { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return s; }); return false; }
                           void stop() { { std::lock_guard<std::mutex> l(m); s = true; } cv.notify_all(); }
                           int poll(std::uint64_t, std::uint32_t* st) { *st = 2; return 0; }
                           int reap(std::uint64_t, qcel_asio::job_result*) { return -1; }
                           std::mutex m; std::condition_variable cv; bool s = false; } dev;
            qcel_asio::completion_service<never> svc(io, dev);
            svc.async_wait(5, [&](std::error_code ec, qcel_asio::job_result) { got = ec; });
        }
        io.run();
        CHECK(got == std::errc::operation_canceled);
    }
    std::printf("asio: ok (callbacks, futures, a lost-event device, already-done and unknown jobs, a second waiter refused, cancellation at shutdown)\n");
    return 0;
}
