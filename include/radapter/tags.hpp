#pragma once
#include "radapter/radapter.hpp"
#include "radapter/function.hpp"
#include <vector>

namespace radapter {

class RADAPTER_API TagRegistry {
public:
    enum class Quality : uint8_t { Good, CommFail };
    static constexpr const char* qualityStr(Quality q) noexcept {
        return q == Quality::Good ? "good" : "comm_fail";
    }

    struct Tag {
        Value value;
        int64_t ts = 0;
        Quality quality = Quality::CommFail;
        WorkerHandle source;
        string field;
        std::vector<LuaFunction> subscribers;
    };

    LuaValue changedListeners;
    LuaValue changedObj;

    explicit TagRegistry(Instance* inst);

    void Subscribe(string const& tagName, LuaFunction fn);
    Tag const* GetTag(string const& tagName) const;
    vector<string> TagNames() const;
    void Advertise(Worker* w, vector<string> const& fields);

    // get-or-create the per-tag listener list behind tags.changed["name"]
    LuaValue& PerTagListeners(string const& tagName);

    // called from worker_notify before Lua listeners fire
    void onWorkerMsg(Worker* w, Value const& msg);
    void onWorkerEvent(Worker* w, Value const& msg);

    void onWorkerCreated(Worker* w);

    // name, value, quality — for the GUI's tags proxy
    Signal<void(string const&, Value const&, string const&)> tagChanged;

private:
    void setWorkerQuality(Worker* w, Quality q);
    void updateTag(string const& tagName, Value const& value, Worker* source);
    void notifyTag(string const& tagName, Tag const& tag);

    Instance* _inst;
    std::map<string, Tag> _tags;
    std::map<string, LuaValue> _perTag; // per-tag changed-listener lists
    Signal<void(Worker*)>::Connection _workerCreatedConn;
};

} // namespace radapter
