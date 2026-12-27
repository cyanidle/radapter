#include "radapter/sql.hpp"
#include "radapter/worker.hpp"
#include "pg_async.hpp"
#include <memory>

RADAPTER_PLUGIN(radapter_pq, "radapter_pq", "sql") {
    auto factory = [](radapter::Loop* loop, radapter::sql::SqlConfig const& config)
        -> std::unique_ptr<radapter::sql::SqlBackend>
    {
        return std::make_unique<radapter::sql::PgAsync>(loop, config);
    };
    radapter::sql::RegisterSqlBackend(radapter, "qpsql", factory);
    radapter::sql::RegisterSqlBackend(radapter, "postgres", factory);
    radapter::sql::RegisterSqlBackend(radapter, "postgresql", factory);
    radapter::sql::RegisterSqlBackend(radapter, "pq", factory);
}
