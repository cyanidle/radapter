#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace radapter {

/// A signal with the signature T (`R(Args...)`); `Signal<>` and `Signal<void>`
/// are signals without arguments.
template<typename Sig = void()>
class Signal;

template<typename R, typename... Args>
class Signal<R(Args...)> {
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
        auto entry = std::make_pair(id, std::make_shared<Slot>(std::move(fn)));
        if (emitDepth > 0) {
            ensureCopy();
            pending.push_back(std::move(entry));
        } else {
            entries.push_back(std::move(entry));
        }
        return {id};
    }

    void disconnect(Connection c) {
        if (!c.id) {
            return;
        }
        std::vector<Entry>* list = &entries;
        if (emitDepth > 0) {
            ensureCopy();
            list = &pending;
        }
        for (auto it = list->begin(); it != list->end(); ++it) {
            if (it->first == c.id) {
                list->erase(it);
                return;
            }
        }
    }

    void operator()(Args... args) const {
        struct Guard {
            Signal const* self;
            explicit Guard(Signal const* s) : self(s) {
                ++self->emitDepth;
            }
            ~Guard() {
                if (--self->emitDepth == 0 && self->copied) {
                    self->entries.swap(self->pending);
                    self->copied = false;
                }
            }
        } guard(this);
        for (auto const& entry: entries) {
            auto const& fn = *entry.second;
            if (fn) {
                fn(args...);
            }
        }
    }

    bool empty() const { return (copied ? pending : entries).empty(); }

private:
    using Entry = std::pair<uint64_t, std::shared_ptr<Slot>>;

    void ensureCopy() const {
        if (!copied) {
            pending = entries;
            copied = true;
        }
    }

    mutable std::vector<Entry> entries;
    mutable std::vector<Entry> pending;
    mutable int emitDepth = 0;
    mutable bool copied = false;
    uint64_t nextId = 1;
};

template<>
class Signal<void> : public Signal<void()> {
public:
    Signal() = default;
};

}
