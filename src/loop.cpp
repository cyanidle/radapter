#include "radapter/loop.hpp"
#include "radapter/logs.hpp"
#include "uv.hpp"
#include <uv.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif
#include <thread>
#include <unordered_map>
#include <utility>

namespace radapter {

namespace {
thread_local int loopThreadDepth = 0;
}

// Outlives the loop: a future resolved after the loop is gone cancels its
// continuation instead of posting into a destroyed Loop.
struct LoopAlive {
    std::mutex mx;
    Loop* loop = nullptr;
};

struct LoopExecutor final : fut::Executor {
    explicit LoopExecutor(std::shared_ptr<LoopAlive> a) : alive(std::move(a)) {}
    std::shared_ptr<LoopAlive> alive;

    Status Execute(Job job) noexcept override {
        std::lock_guard lk(alive->mx);
        if (!alive->loop) {
            return Cancel;
        }
        alive->loop->Post(std::move(job));
        return Defer;
    }
};

struct Loop::Impl {
    uv_loop_t loop{};
    std::shared_ptr<LoopAlive> alive;
    rc::Strong<fut::Executor> executor;
    std::thread::id thread;
    Id nextId = 1;
    std::unordered_map<Id, uv_timer_t*> timers;
    std::unordered_map<Id, uv_poll_t*> polls;
    std::unordered_map<Id, uv_signal_t*> sigHandles;
    std::mutex postMutex;
    std::deque<Fn> posted;
    uv_async_t* async = nullptr;
    Fn wakeup;
    bool stopRequested = false;
    bool inUvRun = false;
    int callbackDepth = 0;

    void notifyWakeup() {
        if (wakeup) wakeup();
    }

    // posted callbacks never run inside uv_run: a callback may start a nested Loop::Run
    void drainPosted() {
        for (;;) {
            std::deque<Loop::Fn> batch;
            {
                std::lock_guard lk(postMutex);
                batch.swap(posted);
            }
            if (batch.empty()) return;
            for (auto& fn: batch) {
                if (fn) fn();
            }
        }
    }

    static void onAsync(uv_async_t*) {
    }
};

namespace {

struct CallbackScope {
    Loop::Impl* owner;
    explicit CallbackScope(Loop::Impl* o) : owner(o) { ++owner->callbackDepth; }
    ~CallbackScope() { --owner->callbackDepth; }
};

struct UvRunScope {
    Loop::Impl* owner;
    explicit UvRunScope(Loop::Impl* o) : owner(o) { owner->inUvRun = true; }
    ~UvRunScope() { owner->inUvRun = false; }
};

struct StopScope {
    Loop::Impl* owner;
    bool prev;
    explicit StopScope(Loop::Impl* o) : owner(o), prev(std::exchange(o->stopRequested, false)) {}
    ~StopScope() { owner->stopRequested = prev; }
};

struct TimerHandle {
    uv_timer_t h{};
    Loop::Impl* owner = nullptr;
    Loop::Id id = 0;
    Loop::Fn cb;
    bool repeat = false;
};

struct PollHandle {
    uv_poll_t h{};
    Loop::Impl* owner = nullptr;
    Loop::Id id = 0;
    Loop::PollFn cb;
    int fd = -1;
};

struct SignalHandle {
    uv_signal_t h{};
    Loop::Impl* owner = nullptr;
    Loop::Id id = 0;
    Loop::Fn cb;
};

void onTimerClosed(uv_handle_t* h) {
    delete static_cast<TimerHandle*>(h->data);
}

void onPollClosed(uv_handle_t* h) {
    delete static_cast<PollHandle*>(h->data);
}

void onSignalClosed(uv_handle_t* h) {
    delete static_cast<SignalHandle*>(h->data);
}

void onTimer(uv_timer_t* t) {
    auto* handle = static_cast<TimerHandle*>(reinterpret_cast<uv_handle_t*>(t)->data);
    CallbackScope scope(handle->owner);
    if (!handle->repeat) {
        auto cb = std::move(handle->cb);
        handle->owner->timers.erase(handle->id);
        uv_timer_stop(t);
        uv_close(reinterpret_cast<uv_handle_t*>(t), onTimerClosed);
        if (cb) cb();
        return;
    }
    if (handle->cb) handle->cb();
}

void onPoll(uv_poll_t* p, int status, int events) {
    auto* handle = static_cast<PollHandle*>(reinterpret_cast<uv_handle_t*>(p)->data);
    auto* owner = handle->owner;
    CallbackScope scope(owner);
    if (status < 0) {
        auto cb = std::move(handle->cb);
        owner->polls.erase(handle->id);
        uv_poll_stop(p);
        uv_close(reinterpret_cast<uv_handle_t*>(p), onPollClosed);
        owner->notifyWakeup();
        if (cb) cb(handle->fd, status, events);
        return;
    }
    if (handle->cb) handle->cb(handle->fd, status, events);
}

void onSignal(uv_signal_t* s, int) {
    auto* handle = static_cast<SignalHandle*>(reinterpret_cast<uv_handle_t*>(s)->data);
    CallbackScope scope(handle->owner);
    if (handle->cb) handle->cb();
}

// libuv opens its internal descriptors (epoll, io_uring, inotify) with plain open()
// and asserts none lands on 0..2, so a host that closed a standard descriptor would
// abort at loop teardown.
void ensureStdDescriptors()
{
#ifndef _WIN32
    for (int fd = 0; fd <= 2; ++fd) {
        if (fcntl(fd, F_GETFD) != -1 || errno != EBADF) {
            continue;
        }
        if (::open("/dev/null", fd == 0 ? O_RDONLY : O_WRONLY) < 0) {
            Raise("cannot reopen closed descriptor {}: {}", fd, std::strerror(errno));
        }
    }
#endif
}

}


Loop::Loop()
{
    d = new Impl;
    d->thread = std::this_thread::get_id();
    ensureStdDescriptors();
    if (int rc = uv_loop_init(&d->loop); rc < 0) {
        delete d;
        Raise("uv_loop_init failed: {}", uv_strerror(rc));
    }
    ++loopThreadDepth;
    auto* async = new uv_async_t;
    async->data = d;
    if (int rc = uv_async_init(&d->loop, async, Impl::onAsync); rc < 0) {
        delete async;
        uv_loop_close(&d->loop);
        delete d;
        Raise("uv_async_init failed: {}", uv_strerror(rc));
    }
    d->async = async;
    d->alive = std::make_shared<LoopAlive>();
    d->alive->loop = this;
    d->executor = new LoopExecutor{d->alive};
}

Loop::~Loop()
{
    {
        std::lock_guard lk(d->alive->mx);
        d->alive->loop = nullptr;
    }
    ClearPosted();
    for (auto& [id, t]: d->timers) {
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(t))) {
            uv_close(reinterpret_cast<uv_handle_t*>(t), onTimerClosed);
        }
    }
    for (auto& [id, p]: d->polls) {
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(p))) {
            uv_close(reinterpret_cast<uv_handle_t*>(p), onPollClosed);
        }
    }
    for (auto& [id, s]: d->sigHandles) {
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(s))) {
            uv_close(reinterpret_cast<uv_handle_t*>(s), onSignalClosed);
        }
    }
    d->timers.clear();
    d->polls.clear();
    d->sigHandles.clear();
    uv_close(reinterpret_cast<uv_handle_t*>(d->async), [](uv_handle_t* h) {
        delete reinterpret_cast<uv_async_t*>(h);
    });
    uv_run(&d->loop, UV_RUN_DEFAULT);
    uv_loop_close(&d->loop);
    delete d;
    --loopThreadDepth;
}

bool Loop::IsLoopThread() const
{
    return std::this_thread::get_id() == d->thread;
}

bool Loop::OnLoopThread()
{
    return loopThreadDepth > 0;
}

int Loop::Run()
{
    if (d->inUvRun || d->callbackDepth > 0) {
        Raise("Loop::Run must not be called from inside a loop callback");
    }
    StopScope stop(d);
    int rc = 1;
    for (;;) {
        d->drainPosted();
        if (d->stopRequested) break;
        {
            UvRunScope run(d);
            rc = uv_run(&d->loop, UV_RUN_ONCE);
        }
        d->drainPosted();
        if (d->stopRequested || rc == 0) break;
    }
    return rc;
}

void Loop::RunOnce()
{
    if (d->inUvRun || d->callbackDepth > 0) {
        Raise("Loop::RunOnce must not be called from inside a loop callback");
    }
    {
        UvRunScope run(d);
        uv_run(&d->loop, UV_RUN_NOWAIT);
    }
    d->drainPosted();
}

void Loop::Stop()
{
    d->stopRequested = true;
    if (d->inUvRun) {
        uv_stop(&d->loop);
    }
}

int Loop::BackendFd() const
{
    return uv_backend_fd(&d->loop);
}

int Loop::BackendTimeout() const
{
    return uv_backend_timeout(&d->loop);
}

uv_loop_t* LoopAccess::Uv(Loop* loop)
{
    return &loop->d->loop;
}

Loop::Id Loop::StartTimer(uint64_t timeout_ms, Fn cb, bool repeat)
{
    auto* handle = new TimerHandle;
    handle->owner = d;
    handle->cb = std::move(cb);
    handle->repeat = repeat;
    int rc = uv_timer_init(&d->loop, &handle->h);
    if (rc < 0) {
        delete handle;
        Raise("uv_timer_init failed: {}", uv_strerror(rc));
    }
    handle->h.data = handle;
    handle->id = d->nextId++;
    d->timers[handle->id] = &handle->h;
    // libuv treats a 0 repeat interval as a one-shot timer
    uint64_t repeat_ms = repeat ? std::max<uint64_t>(timeout_ms, 1) : 0;
    rc = uv_timer_start(&handle->h, onTimer, timeout_ms, repeat_ms);
    if (rc < 0) {
        d->timers.erase(handle->id);
        uv_close(reinterpret_cast<uv_handle_t*>(&handle->h), onTimerClosed);
        Raise("uv_timer_start failed: {}", uv_strerror(rc));
    }
    d->notifyWakeup();
    return handle->id;
}

void Loop::StopTimer(Id id)
{
    if (auto it = d->timers.find(id); it != d->timers.end()) {
        auto* t = it->second;
        d->timers.erase(it);
        uv_timer_stop(t);
        uv_close(reinterpret_cast<uv_handle_t*>(t), onTimerClosed);
        d->notifyWakeup();
    }
}

void Loop::Post(Fn cb)
{
    if (!cb) return;
    {
        std::lock_guard lk(d->postMutex);
        d->posted.push_back(std::move(cb));
    }
    uv_async_send(d->async);
}

void Loop::ClearPosted()
{
    std::deque<Fn> dropped;
    {
        std::lock_guard lk(d->postMutex);
        dropped.swap(d->posted);
    }
}

rc::Strong<fut::Executor> Loop::Executor() const
{
    return d->executor;
}

Loop::Id Loop::StartPoll(int fd, int events, PollFn cb)
{
    auto* handle = new PollHandle;
    handle->owner = d;
    handle->cb = std::move(cb);
    handle->fd = fd;
#ifdef _WIN32
    // the caller passes the OS socket handle (curl, mosquitto, libpq), not a CRT fd
    int rc = uv_poll_init_socket(&d->loop, &handle->h, static_cast<uv_os_sock_t>(fd));
#else
    int rc = uv_poll_init(&d->loop, &handle->h, fd);
#endif
    if (rc < 0) {
        delete handle;
        Raise("uv_poll_init({}) failed: {}", fd, uv_strerror(rc));
    }
    handle->h.data = handle;
    handle->id = d->nextId++;
    d->polls[handle->id] = &handle->h;
    rc = uv_poll_start(&handle->h, events, onPoll);
    if (rc < 0) {
        d->polls.erase(handle->id);
        uv_close(reinterpret_cast<uv_handle_t*>(&handle->h), onPollClosed);
        Raise("uv_poll_start({}) failed: {}", fd, uv_strerror(rc));
    }
    d->notifyWakeup();
    return handle->id;
}

void Loop::UpdatePoll(Id id, int events)
{
    auto it = d->polls.find(id);
    if (it == d->polls.end()) {
        Raise("UpdatePoll: unknown poll {}", id);
    }
    int rc = uv_poll_start(it->second, events, onPoll);
    if (rc < 0) {
        Raise("uv_poll_start failed: {}", uv_strerror(rc));
    }
    d->notifyWakeup();
}

void Loop::StopPoll(Id id)
{
    if (auto it = d->polls.find(id); it != d->polls.end()) {
        auto* p = it->second;
        d->polls.erase(it);
        uv_poll_stop(p);
        uv_close(reinterpret_cast<uv_handle_t*>(p), onPollClosed);
        d->notifyWakeup();
    }
}

Loop::Id Loop::StartSignal(int signum, Fn cb)
{
    auto* handle = new SignalHandle;
    handle->owner = d;
    handle->cb = std::move(cb);
    int rc = uv_signal_init(&d->loop, &handle->h);
    if (rc < 0) {
        delete handle;
        Raise("uv_signal_init failed: {}", uv_strerror(rc));
    }
    handle->h.data = handle;
    handle->id = d->nextId++;
    d->sigHandles[handle->id] = &handle->h;
    rc = uv_signal_start(&handle->h, onSignal, signum);
    if (rc < 0) {
        d->sigHandles.erase(handle->id);
        uv_close(reinterpret_cast<uv_handle_t*>(&handle->h), onSignalClosed);
        Raise("uv_signal_start failed: {}", uv_strerror(rc));
    }
    d->notifyWakeup();
    return handle->id;
}

void Loop::StopSignal(Id id)
{
    if (auto it = d->sigHandles.find(id); it != d->sigHandles.end()) {
        auto* s = it->second;
        d->sigHandles.erase(it);
        uv_signal_stop(s);
        uv_close(reinterpret_cast<uv_handle_t*>(s), onSignalClosed);
        d->notifyWakeup();
    }
}

void Loop::SetWakeup(Fn cb)
{
    d->wakeup = std::move(cb);
}

uint64_t Loop::NowMs()
{
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

}
