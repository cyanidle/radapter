#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace radapter {

namespace detail {

template<typename Sig>
class SignalBase;

template<typename... Args>
class SignalBase<void(Args...)> {
public:
    using Slot = std::function<void(Args...)>;
    struct Connection {
        uint64_t id = 0;
        explicit operator bool() const { return id != 0; }
    };

    SignalBase() = default;
    SignalBase(SignalBase const&) = delete;
    SignalBase& operator=(SignalBase const&) = delete;

    Connection connect(Slot fn) {
        auto id = nextId++;
        entries.emplace_back(id, std::make_shared<Slot>(std::move(fn)));
        return {id};
    }

    void disconnect(Connection c) {
        if (!c.id) {
            return;
        }
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            if (it->first == c.id) {
                entries.erase(it);
                return;
            }
        }
    }

    void operator()(Args... args) const {
        std::vector<std::shared_ptr<Slot>> copy;
        copy.reserve(entries.size());
        for (auto const& entry: entries) {
            copy.push_back(entry.second);
        }
        for (auto& fn: copy) {
            if (fn && *fn) {
                (*fn)(args...);
            }
        }
    }

    bool empty() const { return entries.empty(); }

private:
    std::vector<std::pair<uint64_t, std::shared_ptr<Slot>>> entries;
    uint64_t nextId = 1;
};

}

/// A signal with the signature T (`void(Args...)`); `void`, the default, is a
/// signal without arguments.
template<typename T = void>
class Signal : public detail::SignalBase<std::conditional_t<std::is_void_v<T>, void(), T>> {
    using Base = detail::SignalBase<std::conditional_t<std::is_void_v<T>, void(), T>>;
public:
    using Slot = typename Base::Slot;
    using Connection = typename Base::Connection;
};

}
