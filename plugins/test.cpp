#include "radapter/radapter.hpp"
#include "radapter/worker.hpp"
#include "radapter/config.hpp"
#include "radapter/json.hpp"
#include <qtimer.h>

using namespace radapter;

struct TestPluginConfig {
    WithDefault<int> delay = 1000;
};

RAD_DESCRIBE(TestPluginConfig) {
    RAD_MEMBER(delay);
}

class TestPlugin final : public radapter::Worker {
    Q_OBJECT

    TestPluginConfig config;
public:
    TestPlugin(TestPluginConfig config, Instance* inst) :
        Worker(inst, "test_plugin"),
        config(config)
    {
        auto timer = new QTimer(this);
        timer->callOnTimeout(this, [this]{
            auto* L = _Inst->_L;
            auto msg = Value::Map(L);
            msg.Set("from_plugin", Value::From(L, string_view("Hello!")));
            emit SendMsg(msg);
        });
        timer->start(config.delay.value);
    }
    void OnMsg(Value const& msg) override {
        Info("Msg: {}", msg.IsValid() ? JsonOf(msg) : string("nil"));
        emit SendEventField("msg", Value::From(_Inst->_L, string_view("received")));
    }
};

RADAPTER_PLUGIN(Test, "radapter.plugins.Test") {
    radapter->Info("global!", "Log on plugin load!");
    auto* L = radapter->_L;
    auto list = Value::List(L);
    for (auto& arg : args) list.Append(arg);
    radapter->RegisterGlobal("test_plugin_args", list);
    radapter->RegisterWorker<TestPlugin>("TestPlugin");
}

#include "test.moc"
