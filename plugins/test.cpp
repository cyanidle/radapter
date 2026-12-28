#include "radapter/radapter.hpp"
#include "radapter/worker.hpp"
#include "radapter/config.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include "radapter/can.hpp"
#include "radapter/sql.hpp"

using namespace radapter;

class TestSqlBackend final : public sql::SqlBackend {
public:
    fut::Future<sql::Rows> Exec(string text, vector<sql::SqlValue>) override {
        fut::Promise<sql::Rows> prom;
        auto res = prom.GetFuture();
        sql::SqlValue cell;
        cell.kind = sql::SqlValue::Kind::Text;
        cell.s = std::move(text);
        prom(sql::Rows{{std::move(cell)}});
        return res;
    }
    void Close() override {}
};

class TestCanBackend final : public can::CanBackend {
    vector<can::FilterSpec> filters;
    FrameFn onFrame;
    ErrorFn onError;
public:
    void Send(can::BusFrame const&) override {}
    void SetFilters(vector<can::FilterSpec> const& value) override { filters = value; }
    vector<can::FilterSpec> const& Filters() const override { return filters; }
    void SetOnFrame(FrameFn fn) override { onFrame = std::move(fn); }
    void SetOnError(ErrorFn fn) override { onError = std::move(fn); }
    bool CanFd() const override { return false; }
    void Close() override {}
};

struct TestPluginConfig {
    WithDefault<int> delay = 1000;
};

RAD_DESCRIBE(TestPluginConfig) {
    RAD_MEMBER(delay);
}

class TestPlugin final : public radapter::Worker {
    TestPluginConfig config;
public:
    TestPlugin(TestPluginConfig config, Instance* inst) :
        Worker(inst, "test_plugin"),
        config(config)
    {
        inst->GetLoop()->StartTimer(uint64_t(config.delay.value), [this]{
            auto* L = _Inst->_L;
            auto msg = Value::Map(L);
            msg.Set("from_plugin", Value::From(L, string_view("Hello!")));
            SendMsg(msg);
        }, true);
    }
    void OnMsg(Value const& msg) override {
        Info("Msg: {}", msg.IsValid() ? JsonOf(msg) : string("nil"));
        SendEventField("msg", Value::From(_Inst->_L, string_view("received")));
    }
};

RADAPTER_PLUGIN(Test, "radapter_test_plugin") {
    radapter->Info("global!", "Log on plugin load!");
    auto* L = radapter->_L;
    auto list = Value::List(L);
    for (auto& arg : args) list.Append(arg);
    radapter->RegisterGlobal("test_plugin_args", list);
    radapter->RegisterWorker<TestPlugin>("TestPlugin");
    sql::RegisterSqlBackend(radapter, "test", [](Loop*, sql::SqlConfig const&, Worker*) -> std::unique_ptr<sql::SqlBackend> {
        return std::make_unique<TestSqlBackend>();
    });
    can::RegisterCanBackend(radapter, "testcan", [](can::CanConfig const&, Loop*, Instance*) -> std::shared_ptr<can::CanBackend> {
        return std::make_shared<TestCanBackend>();
    });
}
