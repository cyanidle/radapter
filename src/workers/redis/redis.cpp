#include "radapter/radapter.hpp"
#include "builtin.hpp"
#include "fmt/compile.h"
#include "redis_client.hpp"
#include <memory>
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

// redis hash/stream fields are bulk strings: Lua scalars are stringified on write
static string fieldString(Value const& v) {
    switch (v.GetType()) {
    case Value::Type::Nil:
        return {};
    case Value::Type::Bool:
        return v.get<bool>() ? "true" : "false";
    case Value::Type::Number:
        return FormatNumber(v);
    case Value::Type::String:
        return string(v.get<string_view>());
    case Value::Type::Bytes: {
        auto b = v.get<Bytes>();
        return string(reinterpret_cast<char const*>(b.data()), b.size());
    }
    default:
        return {};
    }
}

class Cache : public Worker
{
    CacheConfig config;
    std::unique_ptr<Client> client;
    std::unique_ptr<Client> sub_client;
    Value state;
    string hash_key;
    bool stopping = false;
public:
    Cache(CacheConfig conf, Instance* inst) :
        Worker(inst,
               EnsureName(conf, fmt::format("{}:{}/{}", conf.host.value, conf.port.value,
                                            conf.hash_key ? *conf.hash_key : "-")),
               "redis")
    {
        config = std::move(conf);
        hash_key = config.hash_key.value_or("");
        state = Value::Map(_Inst->_L);
        client = std::make_unique<Client>(config, this);
        sub_client = std::make_unique<Client>(config, this);
        auto onConnected = [this](bool) {
            if (stopping) {
                return;
            }
            if (client->IsConnected() && sub_client->IsConnected() && config.hash_key) {
                subscribeToHash();
            }
        };
        client->onConnected = onConnected;
        client->Start();
        if (config.mode & r) {
            sub_client->onConnected = onConnected;
            sub_client->Start();
        }
    }
    ~Cache() override {
        shutdown();
    }
    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }
    void shutdown() {
        stopping = true;
        if (sub_client) {
            sub_client->Detach();
        }
        if (client) {
            client->Detach();
        }
    }
    void subscribeToHash() {
        if (stopping) {
            return;
        }
        client->Execute({"CONFIG", "GET", "notify-keyspace-events"})
            .ThenSync([this](Value res) {
                string modes;
                if (res.IsList() && res.Size() >= 2) {
                    auto val = res.At(2);
                    if (val.IsString()) {
                        modes = val.get<string>();
                    }
                }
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
                }
                return fut::Resolved<Value>(Value::From(_Inst->_L, string_view("OK")));
            })
            .ThenSync([this](Value res) {
                if (stopping) {
                    return;
                }
                if (!(res.IsString() && res.get<string_view>() == "OK")) {
                    Raise("Could not enable keyevent notifications");
                }
                poll();
                sub_client->PSubscribe(fmt::format("__keyevent@{}__:*", config.db.value),
                                       [this](Client::SubEvent ev) {
                    if (stopping || ev.message != hash_key) {
                        return;
                    }
                    poll();
                });
            })
            .CatchSync([this](std::exception& e) {
                if (stopping) {
                    return;
                }
                Error("Could not subscribe to hash: {}", e.what());
                sub_client->ReconnectLater();
                client->ReconnectLater();
            });
    }
    void poll() {
        if (stopping || !config.hash_key) {
            return;
        }
        client->Execute({"HGETALL", *config.hash_key})
            .ThenSync([this](Value resp) {
                if (stopping) {
                    return;
                }
                if (!resp.IsTable()) {
                    Error("error reading all keys: {}", resp.TypeName());
                    return;
                }
                auto list = resp.Items();
                auto size = list.size();
                size ^= size & 1; //make even
                FlatValue flat;
                flat.reserve(size / 2);
                for (size_t i = 0; i < size; i += 2) {
                    flat.push_back({fieldString(list[i]), list[i + 1]});
                }
                Value unflat = Value::Map(_Inst->_L);
                Unflatten(unflat, flat);
                Value diff = Value::Map(_Inst->_L);
                if (MergePatch(state, unflat, &diff)) {
                    SendMsg(diff);
                }
            })
            .CatchSync([this](std::exception& e) {
                if (stopping) {
                    return;
                }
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
        FlatValue flat;
        Flatten(flat, raw);
        RedisCmd cmd("HMSET");
        cmd.Arg(*config.hash_key);
        for (auto& [k, v]: flat) {
            cmd.Arg(k);
            cmd.Temp(fieldString(v));
        }
        client->Execute(cmd)
            .ThenSync([this](Value resp) {
                if (stopping) {
                    return;
                }
                if (!(resp.IsString() && resp.get<string_view>() == "OK")) {
                    Error("non-ok responce: {}", resp.TypeName());
                }
            })
            .CatchSync([this](std::exception& e) {
                if (stopping) {
                    return;
                }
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
        if (args.size() > 1 && args[1].IsList()) {
            funcIdx = 2;
            for (auto& arg: args[1].Items()) {
                cmd.Temp(string(arg.get<string_view>()));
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
    StreamConfig config;
    std::unique_ptr<Client> client;
    std::unique_ptr<Client> read_client;
    string lastId;
    string lastIdKey;
    bool stopping = false;

public:
    void saveLastId() {
        if (stopping) {
            return;
        }
        client->Execute({"SET", lastIdKey, lastId})
            .CatchSync([this](std::exception& e) {
                if (stopping) {
                    return;
                }
                Error("Could not save last id: {}", e.what());
            });
    }
    void loadIdAndRead() {
        client->Execute({"GET", lastIdKey})
            .AtLastSync([this](Result<Value> res) noexcept {
                if (stopping) {
                    return;
                }
                try {
                    auto v = res.get();
                    lastId = v.IsString() ? v.get<string>() : string{};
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
    // "$" is resolved by the server per command, so re-issuing a blocked
    // XREAD with it would skip entries written between two block windows;
    // anchor to the last existing id once instead.
    void resolveTopAndRead() {
        read_client->Execute({"XREVRANGE", config.stream_key, "+", "-", "COUNT", "1"})
            .AtLastSync([this](Result<Value> res) noexcept {
                if (stopping) {
                    return;
                }
                try {
                    lastId = "0-0";
                    auto v = res.get();
                    if (v.IsTable() && v.Size() > 0) {
                        auto entry = v.At(1);
                        if (entry.IsList() && entry.Size() > 0) {
                            auto id = fieldString(entry.At(1));
                            if (!id.empty()) {
                                lastId = std::move(id);
                            }
                        }
                    }
                    nextRead();
                } catch (std::exception& e) {
                    Error("Could not get last stream id: {}", e.what());
                    lastId = "$";
                    nextRead();
                }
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
        client = std::make_unique<Client>(config, this);
        client->Start();
        if (config.mode & r) {
            read_client = std::make_unique<Client>(config, this);
            read_client->onConnected = [this](bool state) {
                if (stopping || !state) {
                    return;
                }
                if (config.start_from == persistent_id) {
                    loadIdAndRead();
                } else if (config.start_from == start) {
                    lastId = "0-0";
                    nextRead();
                } else {
                    resolveTopAndRead();
                }
            };
            read_client->Start();
        }
    }
    ~Stream() override {
        shutdown();
    }
    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }
    void shutdown() {
        stopping = true;
        if (read_client) {
            read_client->Detach();
        }
        if (client) {
            client->Detach();
        }
    }
    void nextRead() {
        if (stopping) {
            return;
        }
        read_client
            ->Execute({"XREAD", "COUNT", std::to_string(config.entries_per_read.value),
                 "BLOCK", std::to_string(config.block_timeout.value),
                 "STREAMS", config.stream_key, lastId,
            })
            .AtLastSync([this](Result<Value> resp) noexcept {
                if (stopping) {
                    return;
                }
                try {
                    parseReply(resp.get());
                    nextRead();
                } catch (std::exception& e) {
                    Error("error reading stream: {}", e.what());
                }
            });
    }
    void parseReply(Value const& resp) {
        if (!resp.IsValid() || resp.IsNil()) {
            return;
        }
        if (!resp.IsTable()) {
            Error("error reading stream: non list received {}", resp.TypeName());
            return;
        }
        auto outer = resp.At(1);
        if (!outer.IsList() || outer.Size() < 2) {
            return;
        }
        auto entries = outer.At(2);
        if (!entries.IsTable()) {
            return;
        }
        for (auto const& e: entries.Items()) {
            if (!e.IsList() || e.Size() < 2) {
                continue;
            }
            auto nextId = fieldString(e.At(1));
            if (!nextId.empty()) {
                lastId = std::move(nextId);
            }
            auto fields = e.At(2);
            if (!fields.IsTable()) {
                continue;
            }
            auto items = fields.Items();
            auto size = items.size();
            size ^= size & 1;
            FlatValue values;
            for (size_t i = 0; i < size; i += 2) {
                values.push_back({fieldString(items[i]), items[i+1]});
            }
            Value unflat = Value::Map(_Inst->_L);
            Unflatten(unflat, values);
            SendMsg(unflat);
        }
        saveLastId();
    }
    void OnMsg(Value const& raw) override {
        if (!(config.mode & w)) {
            Warn("writing is disabled");
            return;
        }
        FlatValue flat;
        Flatten(flat, raw);
        RedisCmd cmd("XADD");
        cmd.Arg(config.stream_key);
        cmd.Arg("MAXLEN");
        cmd.Arg("~");
        cmd.Temp(std::to_string(config.stream_size.value));
        cmd.Arg("*");
        for (auto& [k, v]: flat) {
            cmd.Arg(k);
            cmd.Temp(fieldString(v));
        }
        client->Execute(cmd).CatchSync([this](std::exception& e) {
            if (stopping) {
                return;
            }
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
