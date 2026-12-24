#include "radapter/radapter.hpp"
#include "radapter/json.hpp"
#include "builtin.hpp"
#include <QTimer>

namespace radapter {

struct TestConfig : WorkerConfig {
    WithDefault<int> delay = 1000;
};


RAD_DESCRIBE(TestConfig) {
    PARENT(WorkerConfig);
    MEMBER("delay", &_::delay);
}

class TestWorker : public Worker {
    Q_OBJECT
public:
    TestConfig conf;
    unsigned current = 0;
    TestWorker(TestConfig config, Instance* parent) :
        Worker(parent, config, "test")
    {
        conf = std::move(config);
        auto timer = new QTimer(this);
        timer->callOnTimeout(this, [this]{
            emit SendMsg(Value::From(_Inst->_L, current++));
        });
        timer->start(conf.delay.value);
    }

    void OnMsg(Value const& msg) override {
        auto sender = CurrentSender();
        if (auto* w = dynamic_cast<Worker*>(builtin::help::ToQObject(sender))) {
            assert(w == this);
        }
        Info("Msg => '{}'", msg.IsValid() ? JsonOf(msg) : string("nil"));
    }

    void Call(std::optional<LuaFunction> fn) {
        if (fn) {
            auto* L = fn->_L;
            fn->CallNoWait({Value::From(L, 1), Value::From(L, 2), Value::From(L, 3)}, "TestWorker");
        }
    }
};

void builtin::workers::test(Instance* inst) {
    inst->RegisterWorker<TestWorker>("TestWorker", {
        {"Call", AsExtraMethod<&TestWorker::Call>},
    });
    inst->RegisterSchema("TestWorker", SchemaFor<TestConfig>);
}

}


#include "test_worker.moc"
