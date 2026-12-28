#include "radapter/sql.hpp"
#include "radapter/worker.hpp"
#include "sqlite_async.hpp"
#include <memory>

RADAPTER_BUILTIN_PLUGIN(sqlite) {
    auto factory = [](radapter::Loop* loop, radapter::sql::SqlConfig const& config, radapter::Worker*)
        -> std::unique_ptr<radapter::sql::SqlBackend>
    {
        return std::make_unique<radapter::sql::SqliteAsync>(loop, config);
    };
    radapter::sql::RegisterSqlBackend(radapter, "qsqlite", factory);
    radapter::sql::RegisterSqlBackend(radapter, "sqlite", factory);
    radapter::sql::RegisterSqlBackend(radapter, "sqlite3", factory);
}
