#include "radapter/sql.hpp"
#include "builtin.hpp"
#include "instance_impl.hpp"
#include "radapter/async_helpers.hpp"
#include "lua.hpp"
#include <cctype>

namespace radapter::sql {

RAD_DESCRIBE(SqlConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(type);
    RAD_MEMBER(db);
    RAD_MEMBER(user);
    RAD_MEMBER(pass);
    RAD_MEMBER(port);
    RAD_MEMBER(reconnect_timeout);
}

using namespace fut;

static string lower(string_view s)
{
    string out(s);
    for (auto& c: out) {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

void RegisterSqlBackend(Instance* inst, string_view name, SqlBackendFactory factory)
{
    inst->_GetPrivate()->sqlBackends.Register(lower(name), std::move(factory));
}

vector<string> SqlBackendNames(Instance* inst)
{
    return inst->_GetPrivate()->sqlBackends.Names();
}

std::unique_ptr<SqlBackend> OpenSqlBackend(Instance* inst, SqlConfig const& config, Loop* loop, Worker* worker)
{
    auto const* factory = inst->_GetPrivate()->sqlBackends.Find(lower(config.type));
    if (!factory) {
        Raise("Sql: unsupported database type '{}' (registered backends: [{}])",
              config.type, fmt::join(SqlBackendNames(inst), ", "));
    }
    return (*factory)(loop, config, worker);
}

static SqlValue paramFromLua(Value const& v)
{
    SqlValue out;
    switch (v.GetType()) {
    case Value::Type::Nil:
        out.kind = SqlValue::Kind::Null;
        break;
    case Value::Type::Bool:
        out.kind = SqlValue::Kind::Bool;
        out.i = v.get<bool>() ? 1 : 0;
        break;
    case Value::Type::Number:
        if (v.IsInteger()) {
            out.kind = SqlValue::Kind::Int;
            out.i = v.get<int64_t>();
        } else {
            out.kind = SqlValue::Kind::Double;
            out.d = v.get<double>();
        }
        break;
    case Value::Type::String:
        out.kind = SqlValue::Kind::Text;
        out.s = v.get<string>();
        break;
    case Value::Type::Bytes: {
        out.kind = SqlValue::Kind::Blob;
        auto b = v.get<Bytes>();
        out.s.assign(reinterpret_cast<char const*>(b.data()), b.size());
        break;
    }
    default:
        Raise("Sql: unsupported parameter type {}", v.TypeName());
    }
    return out;
}

static void pushCell(lua_State* L, SqlValue const& cell)
{
    switch (cell.kind) {
    case SqlValue::Kind::Null:
        lua_pushnil(L);
        break;
    case SqlValue::Kind::Int:
        lua_pushinteger(L, cell.i);
        break;
    case SqlValue::Kind::Bool:
        lua_pushboolean(L, cell.i != 0);
        break;
    case SqlValue::Kind::Double:
        lua_pushnumber(L, cell.d);
        break;
    case SqlValue::Kind::Text:
        lua_pushlstring(L, cell.s.data(), cell.s.size());
        break;
    case SqlValue::Kind::Blob:
        PushBytes(L, Bytes(string_view(cell.s)));
        break;
    }
}

static Value rowsToLua(lua_State* L, Rows const& rows)
{
    auto top = lua_gettop(L);
    try {
        if (!lua_checkstack(L, 6)) {
            Raise("Sql: no Lua stack space");
        }
        lua_createtable(L, int(rows.size()), 0);
        for (size_t r = 0; r < rows.size(); ++r) {
            lua_createtable(L, int(rows[r].size()), 0);
            for (size_t c = 0; c < rows[r].size(); ++c) {
                pushCell(L, rows[r][c]);
                compat::rawseti(L, -2, lua_Integer(c + 1));
            }
            compat::rawseti(L, -2, lua_Integer(r + 1));
        }
        return Value(L, ConsumeTop);
    } catch (...) {
        lua_settop(L, top);
        throw;
    }
}

class SqlWorker final: public Worker {
    SqlConfig config;
    lua_State* L = nullptr;
    std::unique_ptr<SqlBackend> backend;

public:
    SqlWorker(SqlConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, fmt::format("{}:{}", conf.type, conf.db)), "sql")
    {
        config = std::move(conf);
        L = _Inst->_L;
        backend = OpenSqlBackend(_Inst, config, _Inst->GetLoop(), this);
    }

    ~SqlWorker() override {
        close();
    }

    void Destroy() override {
        close();
        Worker::Destroy();
    }

    void close() {
        if (backend) {
            backend->Close();
        }
    }

    Value Exec(vector<Value> const& args) {
        auto argc = args.size();
        if (argc == 0) {
            Raise("Exec(statement[, params][, callback]): expected at least 1 argument");
        }
        string raw = args[0].get<string>();
        vector<SqlValue> binds;
        LuaFunction cb;
        if (argc >= 2 && args[1].IsFunction()) {
            cb = LuaFunction(args[1]);
        } else {
            if (argc >= 2 && args[1].IsList()) {
                for (auto& item: args[1].Items()) {
                    binds.push_back(paramFromLua(item));
                }
            } else if (argc >= 2 && args[1].GetType() != Value::Type::Nil) {
                Raise("Exec(statement[, params][, callback]): params must be a table, got {}",
                      args[1].TypeName());
            }
            if (argc >= 3 && args[2].IsFunction()) {
                cb = LuaFunction(args[2]);
            }
        }
        auto rows = backend->Exec(std::move(raw), std::move(binds));
        auto future = rows.ThenSync([L = L](Rows res) {
            return rowsToLua(L, res);
        });
        if (argc == 1 || (argc == 2 && !cb)) {
            return MakeLuaPromise(this, future);
        }
        ResolveLuaCallback(this, future, cb);
        return {};
    }

    void OnMsg(Value const&) override {
        // TODO: add way to describe schema and append msgs to archive
    }
};

}

void radapter::builtin::workers::sql(radapter::Instance* inst) {
    using namespace radapter::sql;
    inst->RegisterWorker<SqlWorker>("Sql", {
        {"Exec", AsExtraMethod<&SqlWorker::Exec>}
    });
    inst->RegisterSchema<SqlConfig>("Sql");
}
