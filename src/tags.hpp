#pragma once
#include "radapter/radapter.hpp"
#include "radapter/function.hpp"
#include <vector>

namespace radapter {

class TagRegistry : public QObject {
    Q_OBJECT
public:
    enum class Quality : uint8_t { Good, CommFail };
    static constexpr const char* qualityStr(Quality q) noexcept {
        return q == Quality::Good ? "good" : "comm_fail";
    }

    struct Tag {
        Value value;
        qint64 ts = 0;
        Quality quality = Quality::CommFail;
        QPointer<Worker> source;
        string field;
        std::vector<LuaFunction> subscribers;
    };

    LuaValue changedListeners;
    LuaValue changedObj;

    explicit TagRegistry(Instance* inst);

    void Subscribe(string const& tagName, LuaFunction fn);
    Tag const* GetTag(string const& tagName) const;
    QStringList TagNames() const;
    void Advertise(Worker* w, vector<string> const& fields);

    // get-or-create the per-tag listener list behind tags.changed["name"]
    LuaValue& PerTagListeners(string const& tagName);

    // called from worker_notify before Lua listeners fire
    void onWorkerMsg(Worker* w, Value const& msg);
    void onWorkerEvent(Worker* w, Value const& msg);

signals:
    void tagChanged(QString const& name, QVariant const& value, QString const& quality);

public slots:
    void onWorkerCreated(Worker* w);

private:
    void setWorkerQuality(Worker* w, Quality q);
    void updateTag(string const& tagName, Value const& value, Worker* source);
    void notifyTag(string const& tagName, Tag const& tag);

    Instance* _inst;
    std::map<string, Tag> _tags;
    std::map<string, LuaValue> _perTag; // per-tag changed-listener lists
};

} // namespace radapter
