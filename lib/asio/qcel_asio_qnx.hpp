// The Backend of qcel_asio.hpp for the real driver (QNX): a private channel that receives the driver's completion pulses.
// Apache-2.0. One pulse arrives per completed job (SET_EVENT); a wake-up every 50 ms with no pulse is a safety net that makes
// the adapter re-poll its pending jobs, so a lost pulse delays a completion but never loses it.
#pragma once

#include <pthread.h>
#include <sys/neutrino.h>

#include <atomic>
#include <cerrno>

#include "../include/qcel/qcel.h"
#include "qcel_asio.hpp"

namespace qcel_asio {

class qnx_backend {
public:
    // fd: an open /dev/qcel/0 (qcel_open). The backend registers the connection's completion event on a channel of its own.
    explicit qnx_backend(int fd) : fd_(fd)
    {
        chid_ = ChannelCreate(_NTO_CHF_PRIVATE);
        coid_ = ConnectAttach(0, 0, chid_, _NTO_SIDE_CHANNEL, 0);
        struct sigevent ev;
        SIGEV_PULSE_INIT(&ev, coid_, SIGEV_PULSE_PRIO_INHERIT, kCompletion, 0);
        ok_ = chid_ != -1 && coid_ != -1 && MsgRegisterEvent(&ev, fd_) != -1 && qcel_set_event(fd_, &ev) == 0;
    }
    ~qnx_backend()
    {
        if (coid_ != -1) ConnectDetach(coid_);
        if (chid_ != -1) ChannelDestroy(chid_);
    }
    qnx_backend(const qnx_backend&) = delete;
    qnx_backend& operator=(const qnx_backend&) = delete;

    bool ok() const { return ok_; }

    bool wait_event()
    {
        if (stopped_.load()) return false;
        std::uint64_t ns = 50000000ull;
        struct _pulse p;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, nullptr, &ns, nullptr);
        if (MsgReceivePulse(chid_, &p, sizeof p, nullptr) == 0 && p.code == kStop) return false;
        return !stopped_.load();
    }
    void stop()
    {
        stopped_.store(true);
        if (coid_ != -1) MsgSendPulse(coid_, -1, kStop, 0);
    }
    int poll(std::uint64_t id, std::uint32_t* st) { return qcel_poll(fd_, id, st); }
    int reap(std::uint64_t id, job_result* out)
    {
        qcel_wait_t w;
        if (qcel_wait(fd_, id, &w) != 0) return -1; // the job is done, so this returns at once
        out->status = w.status; out->cycles = w.cycles; out->wait_cycles = w.wait_cycles; out->done_seq = w.done_seq;
        return 0;
    }

private:
    static constexpr int kCompletion = _PULSE_CODE_MINAVAIL + 1, kStop = _PULSE_CODE_MINAVAIL + 2;
    int fd_, chid_ = -1, coid_ = -1;
    bool ok_ = false;
    std::atomic<bool> stopped_{false};
};

} // namespace qcel_asio
