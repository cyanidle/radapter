#include "radapter/radapter.hpp"
#include "builtin.hpp"
#include <QSql>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSemaphore>
#include <future/future.hpp>
#include <qthread.h>
#include "radapter/async_helpers.hpp"

namespace radapter::sql {

struct SqlConfig : WorkerConfig {
    string type;
    string db;
    optional<string> user;
    optional<string> pass;
    optional<uint16_t> port;
};

RAD_DESCRIBE(SqlConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(type);
    RAD_MEMBER(db);
    RAD_MEMBER(user);
    RAD_MEMBER(pass);
    RAD_MEMBER(port);
}

using namespace fut;

class SqlWorker final: public Worker {
    Q_OBJECT

    QSqlDatabase db;
    QThread* thread{};
    QObject* other_thread_context{};
    SqlConfig config;
public:
    ~SqlWorker() override {
        if (other_thread_context)
            other_thread_context->deleteLater();
        thread->quit();
        thread->wait();
    }
    SqlWorker(SqlConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, fmt::format("{}:{}", conf.type, conf.db)), "sql")
    {
        config = std::move(conf);
        thread = new QThread(this);
        std::exception_ptr initException;
        QSemaphore sema;
        connect(thread, &QThread::started, [&]{
            try {
                db = QSqlDatabase::addDatabase(QString::fromStdString(config.type));
                db.setDatabaseName(QString::fromStdString(config.db));
                if (config.port) {
                    db.setPort(*config.port);
                }
                if (config.user) {
                    db.setUserName(QString::fromStdString(*config.user));
                }
                if (config.pass) {
                    db.setPassword(QString::fromStdString(*config.pass));
                }
                if (!db.open()) {
                    auto err = db.lastError();
                    Raise("Could not open db '{}:{}' => '{}'",
                              config.type, config.db, err.text());
                }
                other_thread_context = new QObject();
            } catch (...) {
                initException = std::current_exception();
            }
            sema.release();
        });
        thread->start();
        sema.acquire();
        if (initException) {
            std::rethrow_exception(initException);
        }
    }

    void doExec(SharedPromise<QVariant>& promise, QString& raw, QVariantList& binds) {
        QString error;
        QVariantList result;
        try {
            QSqlQuery q(db);
            if (!q.prepare(raw)) {
                Raise("Could not prepare '{}' => '{}'", raw, q.lastError().text());
            }
            int idx = 0;
            for (auto& a: binds) {
                q.bindValue(idx++, std::move(a));
            }
            if (!q.exec()) {
                Raise("Could not execute '{}' => '{}'", raw, q.lastError().text());
            }
            while(q.next()) {
                QVariantList nested;
                auto c = q.record().count();
                nested.reserve(c);
                for (auto i = 0; i < c; ++i) {
                    nested.push_back(q.record().value(i));
                }
                result.push_back(nested);
            }
            QMetaObject::invokeMethod(this, [MV(promise), MV(result)]() mutable {
                promise(QVariant(std::move(result)));
            });
        } catch (...) {
            QMetaObject::invokeMethod(this, [MV(promise), exc = std::current_exception()]() mutable {
                promise(std::move(exc));
            });
        }
    }

    // 1: Exec(cmd, function (ok, err) ... end) -> nil
    // 1a: Exec(cmd) -> async thunk with (ok, err)
    // 2: Exec(cmd, params, function (ok, err) ... end) -> nil
    // 2a: Exec(cmd, params) -> async thunk with (ok, err)
    Value Exec(vector<Value> const& args) {
        auto argc = args.size();
        if (argc == 0) {
            Raise("Expected at least 2 arguments");
        }
        QString raw = QString::fromStdString(args[0].get<string>());
        QVariantList binds;
        LuaFunction cb;
        if (argc >= 2 && args[1].IsFunction()) {
            cb = LuaFunction(args[1]);
        } else {
            if (argc >= 2 && args[1].IsList()) {
                for (auto& item: args[1].Items()) {
                    binds.push_back(ToQVariant(item));
                }
            }
            if (argc >= 3 && args[2].IsFunction()) {
                cb = LuaFunction(args[2]);
            }
        }
        SharedPromise<QVariant> promise;
        Future<QVariant> future = promise.GetFuture();
        QMetaObject::invokeMethod(other_thread_context, [this, MV(promise), MV(raw), MV(binds)]() mutable {
            doExec(promise, raw, binds);
        });
        if (args.size() == 1 || (args.size() == 2 && !cb)) {
            //async signature
            return MakeLuaPromise(this, future);
        } else {
            ResolveLuaCallback(this, future, cb);
            return {};
        }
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

#include "sql.moc"
