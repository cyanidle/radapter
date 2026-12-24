#include "radapter/radapter.hpp"
#include "builtin.hpp"
#include <QTimer>
#include "fmt/compile.h"
#include "qtadapter.hpp"
#include "redis_client.hpp"
#include <QFile>
#include <qcoreapplication.h>
#include <set>
#include "radapter/async_helpers.hpp"

namespace radapter::redis {

enum CacheMode {
    r = 1,
    w = 2,
    rw = r | w,
};

RAD_DESCRIBE(CacheMode) {
    MEMBER("r", r);
    MEMBER("w", w);
    MEMBER("rw", rw);
    MEMBER("read", r);
    MEMBER("write", w);
    MEMBER("read_write", rw);
}

struct CacheConfig : Config {
    optional<string> hash_key;
    WithDefault<bool> enable_keyevents = true;
    WithDefault<CacheMode> mode = rw;
};

RAD_DESCRIBE(CacheConfig) {
    PARENT(Config);
    RAD_MEMBER(hash_key);
    RAD_MEMBER(enable_keyevents);
    RAD_MEMBER(mode);
}

enum StreamStart {
    persistent_id,
    top,
    start,
};
RAD_DESCRIBE(StreamStart) {
    MEMBER("persistent_id", persistent_id);
    MEMBER("top", top);
    MEMBER("start", start);
}

struct StreamConfig : Config {
    string stream_key;
    WithDefault<StreamStart> start_from = persistent_id;
    WithDefault<unsigned> stream_size = 1'000'000u;
    WithDefault<unsigned> block_timeout = 30'000u;
    WithDefault<unsigned> entries_per_read = 1'000u;
    WithDefault<string> instance_id = "_";
    WithDefault<string> persistent_prefix = "__radapter";
    WithDefault<CacheMode> mode = rw;
};

RAD_DESCRIBE(StreamConfig) {
    PARENT(Config);
    RAD_MEMBER(stream_key);
    RAD_MEMBER(start_from);
    RAD_MEMBER(stream_size);
    RAD_MEMBER(block_timeout);
    RAD_MEMBER(entries_per_read);
    RAD_MEMBER(instance_id);
    RAD_MEMBER(persistent_prefix);
    RAD_MEMBER(mode);
}

class Cache : public Worker
{
    Q_OBJECT

    CacheConfig config;
    Client* client = nullptr;
    Client* sub_client = nullptr;
    QVariant state;
    QString preped_hash_key;
public:
    Cache(CacheConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, fmt::format("{}:{}/{}", conf.host.value, conf.port.value,
                                            conf.hash_key ? *conf.hash_key : "-")),
               "redis")
    {
        config = std::move(conf);
        preped_hash_key = QString::fromStdString(config.hash_key.value_or(""));
        client = new Client(config, this);
        sub_client = new Client(config, this);
        client->setObjectName(objectName());
        sub_client->setObjectName(objectName() + "_sub");
        connect(client, &Client::Error, this, [=](QString err){
            Error("Error: {}", err);
        });
        auto onConnected = [=]{
            bool ok = client->IsConnected() && sub_client->IsConnected();
            if (ok && config.hash_key) {
                subscribeToHash();
            }
        };
        connect(client, &Client::ConnectedChanged, this, onConnected);
        client->Start();
        if (config.mode & r) {
            connect(sub_client, &Client::ConnectedChanged, this, onConnected);
            sub_client->Start();
        }
    }
    void subscribeToHash() {
        client->Execute({"CONFIG", "GET", "notify-keyspace-events"})
            .ThenSync([this](QVariant res){
                auto modes = res.toString().toStdString();
                std::set<char> sorted{modes.begin(), modes.end()};
                bool missing = sorted.find('E') == sorted.end()
                               || sorted.find('h') == sorted.end();
                if (config.enable_keyevents && missing) {
                    sorted.insert('E');
                    sorted.insert('h');
                    return client->Execute(
                        {"CONFIG", "SET",
                         "notify-keyspace-events",
                         string{sorted.begin(), sorted.end()}
                        });
                } else {
                    return fut::Resolved(QVariant{"OK"});
                }
            })
            .ThenSync([this](QVariant res){
                if (res != "OK") Raise("Could not enable keyevent notifications");
                poll();
                sub_client->PSubscribe(fmt::format("__keyevent@{}__:*", config.db), [this](Client::SubEvent ev){
                    if (ev.message != preped_hash_key) return;
                    poll();
                });
            })
            .CatchSync([this, ref = QPointer(this)](std::exception& e){
                if (!ref) return;
                Error("Could not subscribe to hash: {}", e.what());
                sub_client->ReconnectLater();
                client->ReconnectLater();
            });
    }
    void poll() {
        assert(config.hash_key);
        client->Execute({"HGETALL", *config.hash_key})
            .ThenSync([this](QVariant resp){
                if (resp.metaType().id() != QMetaType::QVariantList) {
                    Error("error reading all keys: {}", resp.toString());
                    return;
                }
                auto list = resp.toList();
                auto size = list.size();
                size ^= size & 1; //make even
                FlatMap flat;
                for (auto i = 0; i < size; i += 2) {
                    flat.push_back({list[i].toString().toStdString(), list[i+1]});
                }
                QVariant unflat;
                Unflatten(unflat, flat);
                QVariant diff;
                if (MergePatch(state, unflat, &diff)) {
                    emit SendMsg(FromQVariant(_Inst->_L, diff));
                }
            })
            .CatchSync([this, ref = QPointer(this)](std::exception& e) {
                if (!ref) return;
                Error("Could not read hash {} => {}", *config.hash_key, e.what());
            });

    }
    void OnMsg(Value const& raw) override {
        if (!(config.mode & w)) {
            Error("write disabled");
            return;
        }
        if (!config.hash_key) {
            Error("cannot handle msg: hash_key not set!");
            return;
        }
        FlatMap flat;
        Flatten(flat, ToQVariant(raw));
        RedisCmd cmd("HMSET");
        cmd.Arg(*config.hash_key);
        for (auto& [k, v]: flat) {
            cmd.Arg(k);
            cmd.Temp(v.toString().toStdString());
        }
        client->Execute(cmd)
            .ThenSync([this](QVariant resp){
                if (resp != "OK") {
                    Error("non-ok responce: {}", resp.toString());
                }
            })
            .CatchSync([this, ref = QPointer(this)](std::exception& e){
                if (!ref) return;
                Error("error writing: {}", e.what());
            });
    }

    // 1: Exec(cmd, function (ok, err) ... end) -> nil
    // 1a: Exec(cmd) -> async thunk with (ok, err)
    // 2: Exec(cmd, {arg1, arg2, ...}, function (ok, err) ... end) -> nil
    // 2a: Exec(cmd, {arg1, arg2, ...}) -> async thunk with (ok, err)
    Value Exec(vector<Value> const& args) {
        if (args.empty()) {
            Raise("Exec(cmd[, args][, callback]): expected at least 1 argument");
        }
        RedisCmd cmd;
        {
            auto raw = args[0].get<string_view>();
            size_t pos = 0;
            while (true) {
                auto next = raw.find(' ', pos);
                cmd.Temp(string(raw.substr(pos, next == string_view::npos ? raw.size() - pos : next - pos)));
                if (next == string_view::npos) break;
                pos = next + 1;
            }
        }
        int funcIdx = 1;
        if (args.size() > 2) {
            funcIdx = 2;
            if (args[1].IsList()) {
                for (auto& arg: args[1].Items()) {
                    cmd.Temp(string(arg.get<string_view>()));
                }
            }
        }
        auto future = client->Execute(cmd);
        if (int(args.size()) == funcIdx) {
            //async signature
            return MakeLuaPromise(this, future);
        }
        if (!args[size_t(funcIdx)].IsFunction()) {
            Raise("Exec: callback (arg #{}) must be a function", funcIdx + 1);
        }
        LuaFunction cb{args[size_t(funcIdx)]};
        ResolveLuaCallback(this, future, cb);
        return {};
    }
};

class Stream : public Worker
{
    Q_OBJECT

    StreamConfig config;
    Client* client = nullptr;
    Client* read_client = nullptr;
    string lastId;

    string lastIdKey;
public:
    void saveLastId() {
        client->Execute({"SET", lastIdKey, lastId})
            .CatchSync([this, ref = QPointer(this)](std::exception& e) mutable {
                if (!ref) return;
                Error("Could not save last id: {}", e.what());
            });
    }
    void loadIdAndRead() {
        client->Execute({"GET", lastIdKey})
            .AtLastSync([this, ref = QPointer(this)](Result<QVariant> res) mutable noexcept {
                if (!ref) return;
                try {
                    lastId = res.get().toString().toStdString();
                } catch (std::exception& e) {
                    Error("Could not get last id: {}", e.what());
                }
                if (lastId.empty()) {
                    Warn("empty last id!");
                    lastId = "0-0";
                }
                Info("will start from persistent id: {}", lastId);
                nextRead();
            });
    }
    Stream(StreamConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, fmt::format("{}:{}/{}", conf.host.value, conf.port.value,
                                            conf.stream_key)),
               "redis")
    {
        config = std::move(conf);
        lastIdKey = fmt::format(
            "{}:{}:{}:last_id",
            config.persistent_prefix.value,
            config.instance_id.value,
            config.stream_key);
        client = new Client(config, this);
        client->setObjectName(objectName());
        client->Start();
        if (config.mode & r) {
            read_client = new Client(config, this);
            read_client->setObjectName(objectName()+"_read");
            read_client->Start();
            connect(read_client, &Client::ConnectedChanged, this, [this](bool state){
                if (state) {
                    if (config.start_from == persistent_id) {
                        loadIdAndRead();
                    } else {
                        if (config.start_from == start) {
                            lastId = "0-0";
                        } else {
                            lastId = "$";
                        }
                        nextRead();
                    }
                }
            });
        }
    }
    void nextRead() {
        read_client
            ->Execute({"XREAD", "COUNT", std::to_string(config.entries_per_read.value),
                 "BLOCK", std::to_string(config.block_timeout.value),
                 "STREAMS", config.stream_key, lastId,
            })
            .AtLastSync([this, ref = QPointer(this)](Result<QVariant> resp){
                if (!ref) return;
                try {
                    parseReply(resp.get());
                    nextRead();
                } catch (std::exception& e) {
                    Error("error reading stream: {}", e.what());
                }
            });
    }
    void parseReply(QVariant resp) {
        if (!resp.isValid())
            return;
        if (resp.metaType().id() != QMetaType::QVariantList) {
            Error("error reading stream: non list received {}", resp.typeName() ? resp.typeName() : "<unk>");
            return;
        }
        auto entries = resp.toList().value(0).toList().value(1).toList();
        for (auto& e: entries) {
            auto pair = e.toList();
            auto nextId = pair.value(0).toString().toStdString();
            if (!nextId.empty()) {
                lastId = std::move(nextId);
            }
            auto fields = pair.value(1).toList();
            auto size = fields.size();
            size ^= size & 1;
            FlatMap values;
            for (auto i = 0; i < size; i += 2) {
                values.push_back({fields[i].toString().toStdString(), fields[i+1]});
            }
            QVariant unflat;
            Unflatten(unflat, values);
            emit SendMsg(FromQVariant(_Inst->_L, unflat));
        }
        saveLastId();
    }
    void OnMsg(Value const& raw) override {
        if (!(config.mode & w)) {
            Warn("writing is disabled");
            return;
        }
        FlatMap flat;
        Flatten(flat, ToQVariant(raw));
        RedisCmd cmd("XADD");
        cmd.Arg(config.stream_key);
        cmd.Arg("MAXLEN");
        cmd.Arg("~");
        cmd.Temp(std::to_string(config.stream_size.value));
        cmd.Arg("*");
        for (auto& [k, v]: flat) {
            cmd.Arg(k);
            cmd.Temp(v.toString().toStdString());
        }
        client->Execute(cmd).CatchSync([this, ref = QPointer(this)](std::exception& e){
            if (!ref) return;
            Error("could not write stream: {}", e.what());
        });
    }
};

}

void radapter::builtin::workers::redis(Instance* inst) {
    inst->RegisterWorker<redis::Cache>("RedisCache", {
        {"Exec", AsExtraMethod<&redis::Cache::Exec>},
    });
    inst->RegisterSchema("RedisCache", SchemaFor<redis::CacheConfig>);

    inst->RegisterWorker<redis::Stream>("RedisStream");
    inst->RegisterSchema("RedisStream", SchemaFor<redis::StreamConfig>);
}

#include "redis.moc"
