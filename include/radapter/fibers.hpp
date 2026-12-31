#pragma once

#include "radapter/export.hpp"
#include <atomic>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include <future/move_func.hpp>
#include "rpcxx/utils.hpp"
#include "future/future.hpp"
#include "rc/rc.hpp"

struct lua_State;

namespace radapter
{

class Instance;
class Fiber;

struct RADAPTER_API FiberPool
{
public:
    FiberPool(Instance* inst, size_t pooledFibers = 8, size_t stackSize = 4 * 1024 * 1024);
    ~FiberPool();

    FiberPool(FiberPool const&) = delete;
    FiberPool& operator=(FiberPool const&) = delete;

    void Run(fut::MoveFunc<void(Fiber*)> closure);

    // Must not be called from a Fiber
    void Stop(unsigned timeout);

    // Existing fiber Lua threads (a fiber that never ran Lua has none)
    void ForEachThread(fut::MoveFunc<void(lua_State*)> fn);

private:
    friend class Fiber;
    struct StepGuard;
    struct Impl;
    std::unique_ptr<Impl> d;
};

struct RADAPTER_API ForcedShutdown : std::exception
{
    ForcedShutdown();
    char const *what() const noexcept override;
};

class RADAPTER_API Fiber : public rc::DefaultBase
{
public:
    lua_State* LuaState();
    bool Unwinding() const;

    static Fiber* Current();

    ~Fiber();
private:
    friend struct FiberPool;
    Fiber(FiberPool* pool);
    friend void RADAPTER_API Await(fut::Future<void> signal);
    struct Impl;
    std::unique_ptr<Impl> d;
};

void RADAPTER_API Await(fut::Future<void> signal);

template<typename T>
T Await(fut::Future<T> fut) {
    // shared: the promise may be resolved on another thread after the waiting
    // fiber has been unwound
    auto value = std::make_shared<std::optional<T>>();
    auto sig = fut.ThenSync([value](T res) {
        value->emplace(std::move(res));
    });
    Await(std::move(sig));
    return std::move(**value);
}

} //radapter
