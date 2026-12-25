#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace radapter {

template<typename... Args>
class Signal {
public:
    using Slot = std::function<void(Args...)>;
    struct Connection {
        uint64_t id = 0;
        explicit operator bool() const { return id != 0; }
    };

    Signal() = default;
    Signal(Signal const&) = delete;
    Signal& operator=(Signal const&) = delete;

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
        if (entries.empty()) {
            return;
        }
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
