// Asio adapter for qcel completions (Apache-2.0). Turns the driver's completion pulses into an Asio asynchronous
// operation: `service.async_wait(job_id, token)` completes (callback, std::future, coroutine: any completion token) with
// the job's result, exactly once, on the handler's executor.
//
// The completion source is a Backend, so the adapter has no QNX dependency of its own and is tested on the host with a
// simulated device. A Backend provides:
//   bool wait_event();                              block until a completion event, a safety-net wake-up or stop();
//                                                   false once stop() has been called
//   void stop();                                    wake wait_event() and make it return false
//   int  poll(std::uint64_t id, std::uint32_t* st); 0 on success; *st: 0 unknown, 1 queued, 2 running, 3 done
//   int  reap(std::uint64_t id, qcel_asio::job_result* out); collect a done job's result (does not block)
// qcel_asio_qnx.hpp is the Backend for the real driver: a channel that receives the driver's completion pulses.
//
// Every wake-up re-polls every pending job, so an event may be lost or coalesced without a job being missed, and a job
// that completed before async_wait was called is found at once. Asio is used header-only (Boost Software License 1.0).
//
// Ordering: each handler runs exactly once, but there is NO ordering guarantee between handlers, nor between a handler and
// the jobs submitted after its job. A completion can be delivered after any number of later submissions. A client must
// therefore not reuse a job's input or output buffers until that job's handler has run; recycle them from the handler.
#pragma once

#include <asio.hpp>

#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace qcel_asio {

struct job_result {
    std::uint16_t status = 0;        // QCEL_E_* completion status
    std::uint64_t cycles = 0;        // device cycles the job ran
    std::uint64_t wait_cycles = 0;   // device cycles from accept to completion
    std::uint64_t done_seq = 0;      // completion order across all clients
};

template <class Backend>
class completion_service {
public:
    completion_service(asio::io_context& io, Backend& be) : io_(io), be_(be), thread_([this] { run(); }) {}
    completion_service(const completion_service&) = delete;
    completion_service& operator=(const completion_service&) = delete;

    ~completion_service()
    {
        be_.stop();
        thread_.join();
        // jobs still pending when the service goes away complete with operation_canceled, so no handler is lost
        std::unordered_map<std::uint64_t, std::unique_ptr<op_base>> left;
        { std::lock_guard<std::mutex> l(mu_); left.swap(pending_); }
        for (auto& kv : left) kv.second->complete(std::make_error_code(std::errc::operation_canceled), job_result{});
    }

    // Completes with (std::error_code, job_result). invalid_argument if the driver does not know the job.
    template <class CompletionToken>
    auto async_wait(std::uint64_t job_id, CompletionToken&& token)
    {
        return asio::async_initiate<CompletionToken, void(std::error_code, job_result)>(
            [this, job_id](auto handler) { start(job_id, std::move(handler)); }, token);
    }

    // Jobs waited on and not yet completed.
    std::size_t pending() const { std::lock_guard<std::mutex> l(mu_); return pending_.size(); }

private:
    struct op_base {
        virtual ~op_base() = default;
        virtual void complete(std::error_code ec, job_result r) = 0;
    };

    template <class Handler>
    struct op final : op_base {
        using executor_type = asio::associated_executor_t<Handler, asio::io_context::executor_type>;
        Handler handler;
        asio::executor_work_guard<executor_type> work;
        op(Handler h, executor_type ex) : handler(std::move(h)), work(ex) {}
        void complete(std::error_code ec, job_result r) override
        {
            auto ex = work.get_executor();
            asio::post(ex, [h = std::move(handler), ec, r]() mutable { std::move(h)(ec, r); });
            work.reset();
        }
    };

    template <class Handler>
    void start(std::uint64_t id, Handler&& handler)
    {
        using H = std::decay_t<Handler>;
        auto ex = asio::get_associated_executor(handler, io_.get_executor());
        auto node = std::make_unique<op<H>>(std::forward<Handler>(handler), ex);
        std::uint32_t st = 0;
        job_result r;
        std::error_code ec;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (be_.poll(id, &st) != 0 || st == 0) ec = std::make_error_code(std::errc::invalid_argument);
            else if (st == 3) { if (be_.reap(id, &r) != 0) ec = std::make_error_code(std::errc::io_error); }
            else if (!pending_.emplace(id, nullptr).second) ec = std::make_error_code(std::errc::device_or_resource_busy); // one waiter per job
            else { pending_[id] = std::move(node); return; }
        }
        node->complete(ec, r); // already done, unknown or refused: complete now, still through the executor
    }

    void run()
    {
        while (be_.wait_event()) sweep();
        sweep();
    }

    // Re-polls every pending job; completes the ones that are done. Each is removed before its handler is posted.
    void sweep()
    {
        std::vector<std::pair<std::unique_ptr<op_base>, std::pair<std::error_code, job_result>>> done;
        {
            std::lock_guard<std::mutex> l(mu_);
            for (auto it = pending_.begin(); it != pending_.end();) {
                std::uint32_t st = 0;
                job_result r;
                std::error_code ec;
                bool fin = false;
                if (be_.poll(it->first, &st) != 0 || st == 0) { ec = std::make_error_code(std::errc::no_such_process); fin = true; }
                else if (st == 3) { if (be_.reap(it->first, &r) != 0) ec = std::make_error_code(std::errc::io_error); fin = true; }
                if (fin) { done.emplace_back(std::move(it->second), std::make_pair(ec, r)); it = pending_.erase(it); }
                else ++it;
            }
        }
        for (auto& d : done) d.first->complete(d.second.first, d.second.second);
    }

    asio::io_context& io_;
    Backend& be_;
    mutable std::mutex mu_;
    std::unordered_map<std::uint64_t, std::unique_ptr<op_base>> pending_;
    std::thread thread_;
};

} // namespace qcel_asio
