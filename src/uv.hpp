#pragma once
#include "radapter/loop.hpp"
#include <uv.h>
#include <memory>

namespace radapter {

// the libuv loop behind Loop, for the engine's own handle creation; plugins
// host the loop through Loop::RunOnce/BackendFd/BackendTimeout instead
struct LoopAccess {
    static uv_loop_t* Uv(Loop* loop);
};

inline uv_loop_t* UvLoop(Loop* loop) {
    return LoopAccess::Uv(loop);
}

namespace uv {

// A heap-allocated libuv handle that keeps its Owner alive until libuv runs the
// close callback. `h` is the first member so a uv_handle_t* round-trips back.
template<typename HandleT, typename Owner>
struct Handle {
    HandleT h{};
    std::shared_ptr<Owner> owner;

    explicit Handle(std::shared_ptr<Owner> o) : owner(std::move(o)) {
        h.data = this;
    }
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;

    static Handle* From(HandleT* raw) {
        return reinterpret_cast<Handle*>(raw);
    }
    HandleT* get() { return &h; }
    operator HandleT*() { return &h; }

    bool IsClosing() const {
        return uv_is_closing(reinterpret_cast<uv_handle_t const*>(&h)) != 0;
    }
    void Close() {
        if (IsClosing()) {
            return;
        }
        uv_close(reinterpret_cast<uv_handle_t*>(&h), [](uv_handle_t* raw) {
            delete reinterpret_cast<Handle*>(raw);
        });
    }
};

}

}
