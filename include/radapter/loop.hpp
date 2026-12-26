#ifndef RADAPTER_LOOP_HPP
#define RADAPTER_LOOP_HPP

#include "radapter/common.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include "future/move_func.hpp"

struct uv_loop_s;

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

    uv_loop_s* Handle() { return _loop; }
    bool IsLoopThread() const;
    /// true when the calling thread owns a live Loop's event loop
    static bool OnLoopThread();

    /// run until Stop()
    int Run();
    /// process pending events without blocking
    void RunOnce();
    void Stop();

    /// one-shot (or repeating) timer; StopTimer is a no-op for an unknown id
    Id StartTimer(uint64_t timeout_ms, Fn cb, bool repeat = false);
    void StopTimer(Id id);

    /// thread-safe: run cb on the loop thread
    void Post(Fn cb);
    /// drop every queued callback without running it
    void ClearPosted();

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
    Impl* d;
    uv_loop_s* _loop;
};

}

#endif //RADAPTER_LOOP_HPP
