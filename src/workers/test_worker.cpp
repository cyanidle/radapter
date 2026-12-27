#include "radapter/radapter.hpp"
#include "radapter/json.hpp"
#include "radapter/loop.hpp"
#include "builtin.hpp"

namespace radapter {

struct TestConfig : WorkerConfig {
    WithDefault<int> delay = 1000;
};


RAD_DESCRIBE(TestConfig) {
    PARENT(WorkerConfig);
    MEMBER("delay", &_::delay);
}

class TestWorker : public Worker {
public:
    TestConfig conf;
    unsigned current = 0;
    Loop::Id timer = 0;

    TestWorker(TestConfig config, Instance* parent) :
        Worker(parent, config, "test")
    {
        conf = std::move(config);
        timer = parent->GetLoop()->StartTimer(uint64_t(conf.delay.value), [this]{
            SendMsg(Value::From(_Inst->_L, current++));
        }, true);
    }

    void stopTimer() {
        if (timer) {
            _Inst->GetLoop()->StopTimer(timer);
            timer = 0;
        }
    }

    void Destroy() override {
        stopTimer();
        Worker::Destroy();
    }

    ~TestWorker() override {
        stopTimer();
    }

    void OnMsg(Value const& msg) override {
        auto sender = CurrentSender();
        if (auto* w = builtin::help::ToWorker(sender)) {
            (void)w;
            assert(w == this);
        }
        Info("Msg => '{}'", msg.IsValid() ? JsonOf(msg) : string("nil"));
    }

    void Call(std::optional<LuaFunction> fn) {
        if (fn) {
            auto* L = fn->_L;
            auto* inst = Instance::FromLua(L);
            fn->Call({Value::From(L, 1), Value::From(L, 2), Value::From(L, 3)},
                [inst](std::string_view err) {
                    inst->Error("TestWorker", "Uncaught error:\n\t{}", err);
                });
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
