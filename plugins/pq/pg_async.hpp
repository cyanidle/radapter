#pragma once
#include "radapter/sql.hpp"
#include "radapter/loop.hpp"
#include <deque>
#include <optional>

struct pg_conn;

namespace radapter::sql {

class PgAsync final : public SqlBackend {
public:
    PgAsync(Loop* loop, SqlConfig const& cfg);
    ~PgAsync() override;
    PgAsync(PgAsync const&) = delete;
    PgAsync& operator=(PgAsync const&) = delete;

    fut::Future<Rows> Exec(string sql, vector<SqlValue> params) override;
    void Close() override;

private:
    struct Job {
        string sql;
        vector<SqlValue> params;
        fut::Promise<Rows> promise;
        Rows rows;
        string error;
    };

    void startNext();
    void start(Job& job);
    void onEvents(int status, int revents);
    void onWritable();
    void onReadable();
    void finish();
    void abort(std::exception_ptr exc);
    void stopPoll();

    Loop* loop;
    pg_conn* pg = nullptr;
    Loop::Id poll = 0;
    std::optional<Job> current;
    std::deque<Job> queue;
    bool closed = false;
};

}
