#pragma once

#include "future/future.hpp"
#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "radapter/backoff.hpp"
#include <forward_list>
#include <functional>
#include <map>

struct redisAsyncContext;

namespace radapter::redis {

struct Config : WorkerConfig {
    WithDefault<string> host = "localhost";
    WithDefault<uint16_t> port = uint16_t(6379);
    WithDefault<uint16_t> db = uint16_t(0);
    WithDefault<unsigned> reconnect_timeout = 1000u;
};

DESCRIBE("redis::Config", Config, void) {
    PARENT(WorkerConfig);
    MEMBER("host", &_::host);
    MEMBER("port", &_::port);
    MEMBER("db", &_::db);
    MEMBER("reconnect_timeout", &_::reconnect_timeout);
}

struct RedisCmd {
    RedisCmd() = default;
    RedisCmd(string_view cmd) {
        Arg(cmd);
    }
    size_t Size() {
        return args.size();
    }
    void Arg(string_view arg) {
        args.push_back(arg);
    }
    // needed if string does not outlive this RedisCmd
    void Temp(string&& arg) {
        args.push_back(string_view{temp_args.emplace_front(std::move(arg))});
    }
private:
    std::forward_list<std::string> temp_args;
    std::vector<std::string_view> args;
    friend class Client;
};

using namespace fut;

class Client {
    Config config;
    Loop* loop;
    lua_State* L;
    bool ok = false;
    bool reconPending = false;
    bool detached = false;
    Loop::Id reconTimer = 0;
    Backoff backoff;
    redisAsyncContext* ctx = nullptr;
    Worker* logger = nullptr;
public:
    // called from the redis callbacks while this client is attached to its worker
    std::function<void(bool)> onConnected;

    Client(Config conf, Worker* worker);
    ~Client();
    void Start();
    bool IsConnected() const;
    void ReconnectLater();
    // stop delivering anything to the worker and release the hiredis context
    void Detach();
    fut::Future<Value> Execute(const string_view* argv, size_t argc);
    fut::Future<Value> Execute(std::initializer_list<string_view> args) {
        return Execute(&*args.begin(), args.size());
    }
    struct SubEvent {
        string channel;
        string message;
    };
    using Subscriber = fut::MoveFunc<void(SubEvent)>;
    void PSubscribe(string_view glob, Subscriber sub);
    fut::Future<Value> Execute(RedisCmd const& args) {
        return Execute(args.args.data(), args.args.size());
    }
private:
    struct Impl;
    void doConnect();
    void reportError(string const& err);
    // hiredis fires a subscription callback one last time with a null reply
    // while freeing the context; that is the cue to release the Subscriber
    void ForgetSubscription(Subscriber const* sub);
    std::map<std::string, Subscriber*> liveSubs;
};

}
