#ifndef RADAPTER_LOOP_HPP
#define RADAPTER_LOOP_HPP

#include "radapter/common.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include "future/executor.hpp"
#include "future/move_func.hpp"

namespace radapter {

/// The instance's event loop (libuv). Timers, polls, signal handlers and posted
/// callbacks are addressed by an id so callers never touch uv handle types.
/// Callbacks run on the loop thread.
class RADAPTER_API Loop {
public:
    struct Impl;
    using Id = uint64_t;

    /// a move-only callable (timers/post may capture move-only state)
    using Fn = fut::MoveFunc<void()>;

    /// status < 0 means the poll failed and was removed (no further callbacks)
    using PollFn = fut::MoveFunc<void(int fd, int status, int revents)>;

    enum PollEvents : int {
        Read = 1,
        Write = 2,
    };

    Loop();
    ~Loop();
    Loop(Loop const&) = delete;
    Loop& operator=(Loop const&) = delete;

    bool IsLoopThread() const;
    /// true when the calling thread owns a live Loop's event loop
    static bool OnLoopThread();

    /// run until Stop()
    int Run();
    /// process pending events without blocking
    void RunOnce();
    void Stop();

    /// fd that becomes readable when the loop has events (the poll backend's),
    /// -1 when there is none: what a host event loop driving RunOnce watches
    int BackendFd() const;
    /// milliseconds until the loop's next timer fires: 0 when events are due
    /// now, -1 when no timer is pending
    int BackendTimeout() const;

    /// one-shot (or repeating) timer; StopTimer is a no-op for an unknown id
    Id StartTimer(uint64_t timeout_ms, Fn cb, bool repeat = false);
    void StopTimer(Id id);

    /// thread-safe: run cb on the loop thread
    void Post(Fn cb);
    /// drop every queued callback without running it
    void ClearPosted();

    /// future executor running continuations on the loop thread (via Post); jobs
    /// submitted after the loop is destroyed are cancelled
    rc::Strong<fut::Executor> Executor() const;

    /// watch fd for readable/writable; cb receives fd, status and PollEvents bits
    Id StartPoll(int fd, int events, PollFn cb);
    void UpdatePoll(Id id, int events);
    void StopPoll(Id id);

    /// signal handler, e.g. SIGINT
    Id StartSignal(int signum, Fn cb);
    void StopSignal(Id id);

    /// called on the loop thread whenever the set of watched handles changes (a
    /// host loop can use it to recompute its own timeout)
    void SetWakeup(Fn cb);

    static uint64_t NowMs();

private:
    friend struct LoopAccess;
    Impl* d;
};

}

#endif //RADAPTER_LOOP_HPP
