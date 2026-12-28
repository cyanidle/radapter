#pragma once
#include "radapter/common.hpp"
#include "radapter/worker.hpp"
#include <future/future.hpp>
#include <future/move_func.hpp>
#include <memory>

namespace radapter {

class Loop;

namespace sql {

struct SqlConfig : WorkerConfig {
    string type;
    string db;
    optional<string> user;
    optional<string> pass;
    optional<uint16_t> port;
    WithDefault<unsigned> reconnect_timeout = 1000u;
};

struct SqlValue {
    enum class Kind { Null, Int, Double, Bool, Text, Blob };
    Kind kind = Kind::Null;
    int64_t i = 0;
    double d = 0;
    string s;
};

using Rows = vector<vector<SqlValue>>;

class RADAPTER_API SqlBackend {
public:
    virtual ~SqlBackend() = default;
    virtual fut::Future<Rows> Exec(string sql, vector<SqlValue> params) = 0;
    virtual void Close() = 0;
};

using SqlBackendFactory = fut::MoveFunc<std::unique_ptr<SqlBackend>(Loop*, SqlConfig const&, Worker*)>;

/// Registers a SQL backend under a type alias (the config `type`, case-insensitive).
void RADAPTER_API RegisterSqlBackend(Instance* inst, string_view name, SqlBackendFactory factory);
std::unique_ptr<SqlBackend> RADAPTER_API OpenSqlBackend(Instance* inst, SqlConfig const& config, Loop* loop, Worker* worker);
vector<string> RADAPTER_API SqlBackendNames(Instance* inst);

}

}
