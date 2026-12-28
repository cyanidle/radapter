#include "redis_client.hpp"
#include "redis_inc.h"
#include "lua.hpp"
#include "../../uv.hpp"
#include "fmt/compile.h"

using namespace radapter;
using namespace radapter::redis;

struct Pending {
    Promise<Value> promise;
};

struct Client::Impl
{
    static void pushReply(lua_State* L, redisReply* reply)
    {
        if (!lua_checkstack(L, 4)) {
            Raise("redis: no Lua stack space");
        }
        if (!reply) {
            lua_pushnil(L);
            return;
        }
        switch (reply->type) {
        case REDIS_REPLY_STRING:
        case REDIS_REPLY_STATUS:
        case REDIS_REPLY_BIGNUM:
        case REDIS_REPLY_VERB:
            lua_pushlstring(L, reply->str ? reply->str : "", reply->len);
            break;
        case REDIS_REPLY_INTEGER:
            lua_pushinteger(L, reply->integer);
            break;
        case REDIS_REPLY_DOUBLE:
            lua_pushnumber(L, reply->dval);
            break;
        case REDIS_REPLY_BOOL:
            lua_pushboolean(L, int(reply->integer & 1));
            break;
        case REDIS_REPLY_NIL:
            lua_pushnil(L);
            break;
        case REDIS_REPLY_ARRAY:
        case REDIS_REPLY_SET: {
            auto top = lua_gettop(L);
            lua_createtable(L, int(reply->elements), 0);
            for (size_t i = 0; i < reply->elements; ++i) {
                try {
                    pushReply(L, reply->element[i]);
                } catch (...) {
                    lua_settop(L, top);
                    throw;
                }
                compat::rawseti(L, -2, lua_Integer(i + 1));
            }
            break;
        }
        case REDIS_REPLY_ERROR:
            Raise("{}", string_view(reply->str ? reply->str : "", reply->len));
        case REDIS_REPLY_MAP:
            Raise("REDIS_REPLY_MAP Unsupported");
        case REDIS_REPLY_ATTR:
            Raise("REDIS_REPLY_ATTR Unsupported");
        case REDIS_REPLY_PUSH:
            Raise("REDIS_REPLY_PUSH Unsupported");
        default:
            lua_pushnil(L);
            break;
        }
    }

    static void connectCallback(const redisAsyncContext* context, int status)
    {
        auto* client = static_cast<Client*>(context->data);
        if (client->detached) {
            client->ctx = nullptr;
            return;
        }
        if (status != REDIS_OK) {
            client->ctx = nullptr; // hiredis frees the failed context once this callback returns
            client->reportError(context->errstr);
            client->ReconnectLater();
        } else {
            redisAsyncCommand(client->ctx, &Impl::dbCallback, nullptr, "SELECT %d",
                              int(client->config.db.value));
        }
    }

    static void disconnectCallback(const redisAsyncContext* context, int)
    {
        auto* client = static_cast<Client*>(context->data);
        client->ctx = nullptr; // the context is freed as soon as this callback returns
        if (client->detached) {
            return;
        }
        client->ok = false;
        if (client->logger) {
            client->logger->Warn("disconnected");
        }
        if (client->onConnected) {
            client->onConnected(false);
        }
        client->ReconnectLater();
    }

    static void dbCallback(redisAsyncContext* ctx, void* rawReply, void*)
    {
        auto* client = static_cast<Client*>(ctx->data);
        if (client->detached) {
            return;
        }
        try {
            auto* reply = static_cast<redisReply*>(rawReply);
            if (!reply) {
                Raise("null reply");
            }
            if (reply->type == REDIS_REPLY_ERROR) {
                Raise("{}", string_view(reply->str ? reply->str : "", reply->len));
            }
            auto status = string_view(reply->str ? reply->str : "", reply->len);
            if (reply->type != REDIS_REPLY_STATUS || status != "OK") {
                Raise("Could not change db to {}", client->config.db.value);
            }
            client->ok = true;
            client->backoff.Reset();
            if (client->logger) {
                client->logger->Info("connected");
            }
            if (client->onConnected) {
                client->onConnected(true);
            }
        } catch (std::exception& e) {
            client->reportError(e.what());
            client->ReconnectLater();
        }
    }

    static void replyCallback(redisAsyncContext* ctx, void* rawReply, void* priv) noexcept try
    {
        auto* pending = static_cast<Pending*>(priv);
        auto* client = static_cast<Client*>(ctx->data);
        auto promise = std::move(pending->promise);
        delete pending;
        try {
            auto* reply = static_cast<redisReply*>(rawReply);
            if (!reply) {
                Raise("null reply");
            }
            auto* L = client->L;
            pushReply(L, reply);
            promise(Value(L, ConsumeTop));
        } catch (...) {
            promise(std::current_exception());
        }
    } catch (std::exception& e) {
        auto* client = static_cast<Client*>(ctx->data);
        client->reportError(fmt::format("Exception in redis callback: {}", e.what()));
    }

    static void subCallback(redisAsyncContext* ctx, void* rawReply, void* priv) noexcept
    {
        auto* client = static_cast<Client*>(ctx->data);
        auto* sub = static_cast<Client::Subscriber*>(priv);
        auto* reply = static_cast<redisReply*>(rawReply);
        if (!reply) { // null reply = hiredis is freeing the context; this callback will not fire again
            client->ForgetSubscription(sub);
            return;
        }
        try {
            if (reply->type != REDIS_REPLY_ARRAY || reply->elements < 3) {
                Raise("Invalid responce: small list?");
            }
            auto* type = reply->element[0];
            if (!type || type->type != REDIS_REPLY_STRING) {
                Raise("Invalid responce");
            }
            if (string_view(type->str, type->len) == "pmessage") {
                if (reply->elements < 4) {
                    Raise("Invalid responce: small list?");
                }
                auto* channel = reply->element[2];
                auto* message = reply->element[3];
                if (!channel || !message ||
                    channel->type != REDIS_REPLY_STRING ||
                    message->type != REDIS_REPLY_STRING) {
                    Raise("Invalid responce: small list?");
                }
                (*sub)(Client::SubEvent{string(channel->str, channel->len),
                                        string(message->str, message->len)});
            }
        } catch (std::exception& e) {
            client->reportError(fmt::format("PSUB: {}", e.what()));
            client->ReconnectLater();
        }
    }
};

Client::Client(Config _conf, Worker* worker) :
    config(std::move(_conf)),
    loop(worker->_Inst->GetLoop()),
    L(worker->_Inst->_L),
    logger(worker)
{}

Client::~Client()
{
    Detach();
}

void Client::Start()
{
    if (detached) {
        return;
    }
    doConnect();
}

bool Client::IsConnected() const
{
    return ok;
}

void Client::reportError(string const& err)
{
    if (logger) {
        logger->Error("{}", err);
    }
}

static string redisFormat(const string_view *argv, size_t argc) {
    string res = fmt::format(FMT_COMPILE("*{}\r\n"), argc);
    for (size_t i = 0; i < argc; ++i) {
        res += fmt::format(FMT_COMPILE("${}\r\n{}\r\n"), argv[i].size(), argv[i]);
    }
    return res;
}

Future<Value> Client::Execute(const string_view *argv, size_t argc)
{
    if (!ctx || detached) {
        return fut::Rejected<Value>(Err("Not connected"));
    }
    if (!argc) {
        return fut::Rejected<Value>(Err("Empty command"));
    }
    string prep;
    try {
        prep = redisFormat(argv, argc);
    } catch (...) {
        return fut::Rejected<Value>(std::current_exception());
    }
    Promise<Value> promise;
    auto fut = promise.GetFuture();
    auto* pending = new Pending{std::move(promise)};
    auto status = redisAsyncFormattedCommand(ctx, &Impl::replyCallback, pending, prep.c_str(), prep.size());
    if (status != REDIS_OK) {
        pending->promise(Err("Could not run command: {} => {}",
                             argv[0], ctx->errstr ? ctx->errstr : ""));
        delete pending;
        ReconnectLater();
    }
    return fut;
}

void Client::PSubscribe(string_view glob, Subscriber _sub)
{
    if (!ctx) {
        Raise("Not connected");
    }
    auto* sub = new Subscriber(std::move(_sub));
    auto status = redisAsyncCommand(ctx, &Impl::subCallback, sub, "PSUBSCRIBE %s", string{glob}.c_str());
    if (status != REDIS_OK) {
        delete sub;
        Raise("Could not psubscribe to: {}", glob);
    }
    auto [it, inserted] = liveSubs.try_emplace(string{glob}, sub);
    if (!inserted) {
        delete it->second; // hiredis replaced the old callback without delivering it
        it->second = sub;
    }
}

void Client::ForgetSubscription(Subscriber const* sub)
{
    for (auto it = liveSubs.begin(); it != liveSubs.end(); ++it) {
        if (it->second == sub) {
            delete it->second;
            liveSubs.erase(it);
            return;
        }
    }
}

void Client::doConnect()
{
    if (detached) {
        return;
    }
    if (ctx) {
        auto* old = ctx;
        ctx = nullptr;
        redisAsyncFree(old);
        // its disconnect callback armed ReconnectLater(); this connect replaces that timer
    }
    if (reconTimer) {
        loop->StopTimer(reconTimer);
        reconTimer = 0;
    }
    reconPending = false;
    auto options = redisOptions{};
    REDIS_OPTIONS_SET_TCP(&options, config.host.value.c_str(), config.port);
    auto* fresh = redisAsyncConnectWithOptions(&options);
    if (!fresh) {
        reportError("Could not create redis context");
        ReconnectLater();
        return;
    }
    if (fresh->err) {
        string err = fresh->errstr;
        redisAsyncFree(fresh);
        reportError(err);
        ReconnectLater();
        return;
    }
    fresh->data = this;
    if (redisLibuvAttach(fresh, UvLoop(loop)) != REDIS_OK) {
        fresh->ev.cleanup = nullptr;
        redisAsyncFree(fresh);
        reportError("Could not attach redis context to the event loop");
        ReconnectLater();
        return;
    }
    ctx = fresh;
    redisAsyncSetConnectCallback(ctx, &Impl::connectCallback);
    redisAsyncSetDisconnectCallback(ctx, &Impl::disconnectCallback);
}

void Client::ReconnectLater()
{
    if (detached || reconPending) {
        return;
    }
    reconPending = true;
    reconTimer = loop->StartTimer(backoff.Next(config.reconnect_timeout.value), [this] {
        reconTimer = 0;
        doConnect();
    });
}

void Client::Detach()
{
    detached = true;
    logger = nullptr;
    onConnected = nullptr;
    if (reconTimer) {
        loop->StopTimer(reconTimer);
        reconTimer = 0;
    }
    reconPending = false;
    if (ctx) {
        auto* ac = ctx;
        ctx = nullptr;
        redisAsyncFree(ac);
    }
    for (auto& [glob, sub] : liveSubs) {
        delete sub;
    }
    liveSubs.clear();
}
