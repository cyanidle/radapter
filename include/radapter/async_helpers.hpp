#ifndef RADAPTER_ASYNC_HELPERS_HPP
#define RADAPTER_ASYNC_HELPERS_HPP

#include <future/future.hpp>
#include <optional>
#include <QPointer>

#include "radapter/radapter.hpp"
#include "radapter/worker.hpp"
#include "radapter/function.hpp"

namespace radapter
{

using namespace fut;

template<typename T>
void ResolveLuaCallback(Worker* worker, Future<T>& fut, LuaFunction& func, std::string ctx = {}) {
    // QPointer: the future may resolve as/after the worker is destroyed (e.g.
    // Worker::shutdown resolves on destroyed), so never deref a dead worker.
    fut.AtLastSync([worker = QPointer(worker), cb = std::move(func), ctx = std::move(ctx)](Result<T> res) mutable noexcept {
        if (!cb) {
            if (!res && worker) worker->Error("Unhandled error (invalid callback): {}");
            return;
        }
        QVariantList args;
        try {
            args = {res.get(), QVariant{}};
        } catch (std::exception& e) {
            args = {QVariant{}, e.what()};
        }
        if (ctx.empty()) {
            ctx = "worker callback: " + (worker ? worker->_Origin : "<dead>");
        }
        cb.CallNoWait(std::move(args), std::move(ctx));
    });
}

QVariant RADAPTER_API MakeLuaPromise(Worker* worker, Future<QVariant>& future);

/// Same as above, for futures that belong to no worker (e.g. spawn).
QVariant RADAPTER_API MakeLuaPromise(Instance* instance, Future<QVariant>& future);

void RunOnLoop(QObject* ctx, fut::MoveFunc<void()> body);

/// Call `fn` on a fresh fiber and WAIT for it, returning its result. Must run on
/// the instance's loop thread outside a fiber (an HTTP/worker event handler): a
/// handler that awaits never completes here, so the call raises instead.
QVariant CallLuaSync(Instance* inst, LuaFunction const& fn, QVariantList const& args);

}

#endif //RADAPTER_ASYNC_HELPERS_HPP
