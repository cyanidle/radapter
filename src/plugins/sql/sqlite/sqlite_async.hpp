#pragma once
#include "radapter/sql.hpp"
#include "radapter/loop.hpp"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

struct sqlite3;

namespace radapter::sql {

/// SQLite offers only a blocking API; this runs its calls one by one on a dedicated
/// thread and delivers the results back on the instance loop thread.
class SqliteAsync final : public SqlBackend {
public:
    SqliteAsync(Loop* loop, SqlConfig const& cfg);
    ~SqliteAsync() override;
    SqliteAsync(SqliteAsync const&) = delete;
    SqliteAsync& operator=(SqliteAsync const&) = delete;

    fut::Future<Rows> Exec(string sql, vector<SqlValue> params) override;
    void Close() override;

private:
    using Task = fut::MoveFunc<void()>;
    void run();

    Loop* loop;
    sqlite3* db = nullptr;
    std::thread thread;
    std::mutex mx;
    std::condition_variable cv;
    std::deque<Task> tasks;
    bool closing = false;
};

}
