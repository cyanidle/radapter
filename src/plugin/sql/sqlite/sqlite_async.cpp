#include "sqlite_async.hpp"
#include <sqlite3.h>
#include <exception>

namespace radapter::sql {

static void execSync(sqlite3* db, string const& sql, vector<SqlValue> const& params, Rows& rows)
{
    sqlite3_stmt* stmt = nullptr;
    int rc = sqlite3_prepare_v2(db, sql.c_str(), int(sql.size()), &stmt, nullptr);
    if (rc != SQLITE_OK) {
        Raise("Could not prepare '{}' => '{}'", sql, sqlite3_errmsg(db));
    }
    if (!stmt) {
        Raise("Could not prepare '{}' => empty statement", sql);
    }
    struct Finalizer {
        sqlite3_stmt* s;
        ~Finalizer() { sqlite3_finalize(s); }
    } finalizer{stmt};
    int expected = sqlite3_bind_parameter_count(stmt);
    if (params.size() != size_t(expected)) {
        Raise("Could not prepare '{}' => statement expects {} parameters, got {}",
              sql, expected, params.size());
    }
    for (size_t i = 0; i < params.size(); ++i) {
        auto const& p = params[i];
        int idx = int(i) + 1;
        switch (p.kind) {
        case SqlValue::Kind::Null:
            rc = sqlite3_bind_null(stmt, idx);
            break;
        case SqlValue::Kind::Int:
        case SqlValue::Kind::Bool:
            rc = sqlite3_bind_int64(stmt, idx, p.i);
            break;
        case SqlValue::Kind::Double:
            rc = sqlite3_bind_double(stmt, idx, p.d);
            break;
        case SqlValue::Kind::Text:
            rc = sqlite3_bind_text(stmt, idx, p.s.data(), int(p.s.size()), SQLITE_TRANSIENT);
            break;
        case SqlValue::Kind::Blob:
            rc = sqlite3_bind_blob(stmt, idx, p.s.data(), int(p.s.size()), SQLITE_TRANSIENT);
            break;
        }
        if (rc != SQLITE_OK) {
            Raise("Could not bind parameter #{} of '{}' => '{}'", idx, sql, sqlite3_errmsg(db));
        }
    }
    int cols = sqlite3_column_count(stmt);
    for (;;) {
        rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            vector<SqlValue> row;
            row.reserve(size_t(cols));
            for (int c = 0; c < cols; ++c) {
                SqlValue cell;
                switch (sqlite3_column_type(stmt, c)) {
                case SQLITE_INTEGER:
                    cell.kind = SqlValue::Kind::Int;
                    cell.i = sqlite3_column_int64(stmt, c);
                    break;
                case SQLITE_FLOAT:
                    cell.kind = SqlValue::Kind::Double;
                    cell.d = sqlite3_column_double(stmt, c);
                    break;
                case SQLITE_TEXT: {
                    cell.kind = SqlValue::Kind::Text;
                    auto* txt = reinterpret_cast<char const*>(sqlite3_column_text(stmt, c));
                    auto len = sqlite3_column_bytes(stmt, c);
                    cell.s.assign(txt ? txt : "", size_t(len));
                    break;
                }
                case SQLITE_BLOB: {
                    cell.kind = SqlValue::Kind::Blob;
                    auto* blob = static_cast<char const*>(sqlite3_column_blob(stmt, c));
                    auto len = sqlite3_column_bytes(stmt, c);
                    cell.s.assign(blob ? blob : "", size_t(len));
                    break;
                }
                default:
                    cell.kind = SqlValue::Kind::Null;
                    break;
                }
                row.push_back(std::move(cell));
            }
            rows.push_back(std::move(row));
            continue;
        }
        if (rc == SQLITE_DONE) {
            break;
        }
        Raise("Could not execute '{}' => '{}'", sql, sqlite3_errmsg(db));
    }
}

SqliteAsync::SqliteAsync(Loop* loop, SqlConfig const& cfg) : loop(loop)
{
    int rc = sqlite3_open_v2(cfg.db.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK) {
        string err = db ? sqlite3_errmsg(db) : "out of memory";
        if (db) {
            sqlite3_close_v2(db);
            db = nullptr;
        }
        Raise("Could not open db '{}:{}' => '{}'", cfg.type, cfg.db, err);
    }
    sqlite3_busy_timeout(db, 5000);
    thread = std::thread([this] { run(); });
}

SqliteAsync::~SqliteAsync()
{
    Close();
}

void SqliteAsync::run()
{
    for (;;) {
        Task task;
        {
            std::unique_lock lk(mx);
            cv.wait(lk, [this] { return closing || !tasks.empty(); });
            if (tasks.empty()) {
                return;
            }
            task = std::move(tasks.front());
            tasks.pop_front();
        }
        task();
    }
}

fut::Future<Rows> SqliteAsync::Exec(string sql, vector<SqlValue> params)
{
    fut::Promise<Rows> promise;
    auto future = promise.GetFuture();
    {
        std::lock_guard lk(mx);
        if (closing) {
            Raise("Sql: database is closed");
        }
        tasks.emplace_back([this, sql = std::move(sql), params = std::move(params),
                            promise = std::move(promise)]() mutable {
            Rows rows;
            std::exception_ptr exc;
            try {
                execSync(db, sql, params, rows);
            } catch (...) {
                exc = std::current_exception();
            }
            loop->Post([promise = std::move(promise), rows = std::move(rows), exc]() mutable {
                if (exc) {
                    promise(exc);
                } else {
                    promise(std::move(rows));
                }
            });
        });
    }
    cv.notify_one();
    return future;
}

void SqliteAsync::Close()
{
    {
        std::lock_guard lk(mx);
        if (closing) {
            return;
        }
        closing = true;
    }
    cv.notify_all();
    if (thread.joinable()) {
        thread.join();
    }
    if (db) {
        sqlite3_close_v2(db);
        db = nullptr;
    }
}

}
