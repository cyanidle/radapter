#pragma once
#include "radapter/sql.hpp"
#include "radapter/loop.hpp"
#include "radapter/backoff.hpp"
#include <deque>
#include <optional>

struct pg_conn;

namespace radapter::sql {

class PgAsync final : public SqlBackend {
public:
    PgAsync(Loop* loop, SqlConfig const& cfg, Worker* worker);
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
    void rejectCurrent(std::exception_ptr exc);
    void loseCurrent(std::exception_ptr exc);
    void connectionLost(string const& reason);
    void reconnect();
    void advanceConnect();
    void onConnectEvents(int status, int revents);
    void watchConnect(int events);
    void connected();
    void failConnect(string const& reason);
    void scheduleReconnect();
    void dropConnection();
    void abort(std::exception_ptr exc);
    void setPoll(int fd, int events);
    void armIdle();
    void stopPoll();
    void stopReconnect();

    Loop* loop;
    WorkerHandle worker;
    string info;
    unsigned reconnectTimeout;
    Backoff backoff;
    pg_conn* pg = nullptr;
    Loop::Id poll = 0;
    int pollFd = -1;
    Loop::Id reconnectTimer = 0;
    std::optional<Job> current;
    std::deque<Job> queue;
    bool closed = false;
    bool connecting = false;
};

}
