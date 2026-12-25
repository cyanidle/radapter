#pragma once
#include <libcanard/canard.h>
#include <string_view>
#include <utility>

struct lua_State;

namespace radapter {
class Value;
}

namespace radapter::can {
    class CyphalWorker;

    struct CanardMessageDynamic
    {
        std::string_view name;
        std::string_view name_and_ver;
        size_t extent;

        using Deserialize = Value (*)(lua_State* L, const uint8_t* buffer, size_t size);
        using Serialize = void (*)(Value const& data, uint8_t* buffer, size_t& size);

        Deserialize deserialize;
        Serialize serialize;
    };
    const CanardMessageDynamic* lookup_canard_type(std::string_view name);
    std::pair<const CanardMessageDynamic*, const CanardMessageDynamic*> lookup_service_types(std::string_view name);
}

template<auto method, typename R, typename...Args>
static R doCanardWrap(CanardInstance *const canard, Args...args)
{
    return (static_cast<radapter::can::CyphalWorker*>(canard->user_reference)->*method)(args...);
}

template<auto method, typename R, typename...Args>
static constexpr auto canardWrap(R(radapter::can::CyphalWorker::*)(Args...))
{
    return doCanardWrap<method, R, Args...>;
}

#define CANARD_WRAP(method) canardWrap<&CyphalWorker::method>(&CyphalWorker::method)
