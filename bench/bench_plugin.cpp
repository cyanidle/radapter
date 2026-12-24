// Benchmark-only plugin: a `Bench` worker that exposes the Lua <-> Value
// message boundary with no side effects, so the benchmarks measure the real
// engine notification path.

#include "radapter/radapter.hpp"
#include "radapter/worker.hpp"
#include <lua.hpp>

using namespace radapter;

namespace {

struct BenchConfig : WorkerConfig {};
RAD_DESCRIBE(BenchConfig) {
    PARENT(WorkerConfig);
}

Value buildDeep(lua_State* L, int depth, int width) {
    if (depth <= 0) {
        auto list = Value::List(L);
        for (int i = 0; i < width; ++i) list.Append(Value::From(L, i));
        return list;
    }
    auto m = Value::Map(L);
    m.Set("a", buildDeep(L, depth - 1, width));
    for (int i = 1; i < width; ++i) {
        m.Set("k" + std::to_string(i), Value::From(L, i));
    }
    return m;
}

int argInt(vector<Value> const& args, size_t idx, int def) {
    if (args.size() <= idx) return def;
    return args[idx].get<int>();
}

class BenchWorker final : public Worker {
    Q_OBJECT
    Value retained;
public:
    BenchWorker(BenchConfig conf, Instance* inst) :
        Worker(inst, conf, "bench")
    {}

    void OnMsg(Value const&) override {}

    Value Noop(vector<Value> const&) { return {}; }

    Value Sink(vector<Value> const&) { return {}; }

    Value Roundtrip(vector<Value> const& args) {
        return args.empty() ? Value{} : args[0];
    }

    Value Echo(vector<Value> const& args) {
        if (!args.empty()) {
            emit SendMsg(args[0]);
        }
        return {};
    }

    Value Deep(vector<Value> const& args) {
        return buildDeep(_Inst->_L, argInt(args, 0, 1), argInt(args, 1, 1));
    }

    Value Prepare(vector<Value> const& args) {
        retained = buildDeep(_Inst->_L, argInt(args, 0, 1), argInt(args, 1, 1));
        return {};
    }

    Value DeepCached(vector<Value> const&) { return retained; }

    Value EchoCached(vector<Value> const&) {
        emit SendMsg(retained);
        return {};
    }
};

} // namespace

RADAPTER_PLUGIN(Bench, "radapter.bench.plugin") {
    radapter->RegisterWorker<BenchWorker>("Bench", {
        {"Noop", AsExtraMethod<&BenchWorker::Noop>},
        {"Sink", AsExtraMethod<&BenchWorker::Sink>},
        {"Roundtrip", AsExtraMethod<&BenchWorker::Roundtrip>},
        {"Echo", AsExtraMethod<&BenchWorker::Echo>},
        {"Deep", AsExtraMethod<&BenchWorker::Deep>},
        {"Prepare", AsExtraMethod<&BenchWorker::Prepare>},
        {"DeepCached", AsExtraMethod<&BenchWorker::DeepCached>},
        {"EchoCached", AsExtraMethod<&BenchWorker::EchoCached>},
    });
    radapter->RegisterSchema("Bench", SchemaFor<BenchConfig>);
}

#include "bench_plugin.moc"
