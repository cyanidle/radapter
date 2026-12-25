#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "builtin.hpp"
#include "../binary_worker.hpp"
#include "../../uv.hpp"
#include <cctype>
#include <csignal>
#include <cstring>

#ifndef SIGKILL
#define SIGKILL 9
#endif

namespace radapter {

struct ProcessConfig : WorkerConfig {
    string program;
    WithDefault<vector<string>> arguments {};
    optional<string> working_dir;
    WithDefault<bool> autostart = true;
    WithDefault<bool> merge_stderr = false;
    std::optional<BinaryConfig> binary;
};

RAD_DESCRIBE(ProcessConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(program);
    RAD_MEMBER(arguments);
    RAD_MEMBER(working_dir);
    RAD_MEMBER(autostart);
    RAD_MEMBER(merge_stderr);
    RAD_MEMBER(binary);
}

// Wraps a child process (uv_spawn). stdout lands on the data channel: in text
// mode as {stdout = <string>}, in binary mode as arbitrary objects decoded by
// the BinaryWorker framing. stderr and lifecycle land on the event channel.
// Inbound messages are written to stdin (text mode: strings/bytes; binary
// mode: arbitrary objects via msgpack framing through BinaryWorker::OnMsg).
class ProcessWorker : public BinaryWorker {
    struct ProcState;
    using PipeHandle = uv::Handle<uv_pipe_t, ProcState>;
    using ProcHandle = uv::Handle<uv_process_t, ProcState>;

    struct WriteReq {
        uv_write_t req{};
        vector<uint8_t> data;
        std::shared_ptr<ProcState> state;
    };

    struct ProcState {
        ProcessWorker* self = nullptr;
        Loop* loop = nullptr;
        ProcHandle* proc = nullptr;
        PipeHandle* in = nullptr;
        PipeHandle* out = nullptr;
        PipeHandle* err = nullptr;
        bool running = false;
        bool started = false;
        bool exitKnown = false;
        int exitStatus = 0;
        int termSignal = 0;
        bool outOpen = false;
        bool errOpen = false;
        bool inOpen = false;
        bool finished = false;
        Loop::Id killTimer = 0;
        char outBuf[65536]{};
        char errBuf[65536]{};
        vector<uint8_t> binBuf;

        static void onExit(uv_process_t* p, int64_t exitStatus, int signal) {
            auto* h = ProcHandle::From(p);
            auto& s = *h->owner;
            s.running = false;
            s.exitKnown = true;
            s.exitStatus = int(exitStatus);
            s.termSignal = signal;
            if (s.killTimer) {
                s.loop->StopTimer(s.killTimer);
                s.killTimer = 0;
            }
            if (s.started && s.self) {
                s.self->maybeFinish();
            }
            if (s.proc) {
                s.proc->Close();
                s.proc = nullptr;
            }
        }

        static void allocBuf(uv_handle_t* h, size_t, uv_buf_t* buf) {
            auto* s = PipeHandle::From(reinterpret_cast<uv_pipe_t*>(h))->owner.get();
            bool isOut = s->out && s->out->get() == reinterpret_cast<uv_pipe_t*>(h);
            buf->base = isOut ? s->outBuf : s->errBuf;
            buf->len = sizeof(s->outBuf);
        }

        static void onOutRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
            auto* h = PipeHandle::From(reinterpret_cast<uv_pipe_t*>(stream));
            auto& s = *h->owner;
            if (nread > 0) {
                if (s.self) s.self->onOutput(string_view(buf->base, size_t(nread)));
                return;
            }
            if (nread == 0) {
                return;
            }
            s.outOpen = false;
            if (nread != UV_EOF && s.self) {
                s.self->Warn("stdout read error: {}", uv_strerror(int(nread)));
            }
            if (s.self) s.self->maybeFinish();
        }

        static void onErrRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf) {
            auto* h = PipeHandle::From(reinterpret_cast<uv_pipe_t*>(stream));
            auto& s = *h->owner;
            if (nread > 0) {
                if (s.self) s.self->onErrorOutput(string_view(buf->base, size_t(nread)));
                return;
            }
            if (nread == 0) {
                return;
            }
            s.errOpen = false;
            if (nread != UV_EOF && s.self) {
                s.self->Warn("stderr read error: {}", uv_strerror(int(nread)));
            }
            if (s.self) s.self->maybeFinish();
        }

        static void onWrite(uv_write_t* req, int status) {
            auto* w = static_cast<WriteReq*>(req->data);
            if (status < 0 && w->state->self) {
                w->state->self->Warn("stdin write error: {}", uv_strerror(status));
            }
            delete w;
        }
    };

    ProcessConfig config;
    std::shared_ptr<ProcState> st;

    void onOutput(string_view data) {
        if (data.empty()) {
            return;
        }
        if (!config.binary) {
            emit SendMsgField("stdout", Value::From(_Inst->_L, data));
        } else {
            st->binBuf.insert(st->binBuf.end(), data.begin(), data.end());
            ReceiveBinary(st->binBuf);
        }
    }

    void onErrorOutput(string_view data) {
        if (config.merge_stderr.value) {
            onOutput(data);
            return;
        }
        if (!data.empty()) {
            emit SendEventField("stderr", Value::From(_Inst->_L, data));
        }
    }

    void closeStdin() {
        if (st->in) {
            st->in->Close();
            st->in = nullptr;
        }
        st->inOpen = false;
    }

    void maybeFinish() {
        if (!st->exitKnown || st->finished || st->outOpen || st->errOpen) {
            return;
        }
        st->finished = true;
        closeStdin();
        if (st->out) {
            st->out->Close();
            st->out = nullptr;
        }
        if (st->err) {
            st->err->Close();
            st->err = nullptr;
        }
        auto L = _Inst->_L;
        auto ev = Value::Map(L);
        ev.Set("finished", Value::From(L, true));
        if (st->termSignal != 0) {
            ev.Set("signal", Value::From(L, true));
            Info("finished (terminated by signal)");
        } else {
            ev.Set("exit_code", Value::From(L, st->exitStatus));
            Info("finished (exit code {})", st->exitStatus);
        }
        emit SendEvent(ev);
    }

    void writeStdin(string_view data) {
        if (data.empty()) {
            return;
        }
        if (!st->running || !st->inOpen || !st->in) {
            Warn("stdin write ignored: process not running");
            return;
        }
        auto* w = new WriteReq;
        w->data.assign(data.begin(), data.end());
        w->state = st;
        w->req.data = w;
        uv_buf_t buf = uv_buf_init(reinterpret_cast<char*>(w->data.data()), unsigned(w->data.size()));
        int rc = uv_write(&w->req, reinterpret_cast<uv_stream_t*>(st->in->get()), &buf, 1, &ProcState::onWrite);
        if (rc < 0) {
            delete w;
            Warn("stdin write error: {}", uv_strerror(rc));
        }
    }

    void closeTransientHandles() {
        closeStdin();
        if (st->out) {
            st->out->Close();
            st->out = nullptr;
        }
        if (st->err) {
            st->err->Close();
            st->err = nullptr;
        }
        if (st->proc && !st->running) {
            st->proc->Close();
            st->proc = nullptr;
        }
    }

    void launch() {
        if (st->running) {
            Warn("already running");
            return;
        }
        closeTransientHandles();
        st->started = false;
        st->exitKnown = false;
        st->finished = false;
        st->exitStatus = 0;
        st->termSignal = 0;
        st->binBuf.clear();

        auto* loop = _Inst->GetLoop()->Handle();
        st->in = new PipeHandle(st);
        uv_pipe_init(loop, st->in->get(), 0);
        st->out = new PipeHandle(st);
        uv_pipe_init(loop, st->out->get(), 0);
        st->err = new PipeHandle(st);
        uv_pipe_init(loop, st->err->get(), 0);
        st->proc = new ProcHandle(st);

        vector<string> argStrings;
        argStrings.push_back(config.program);
        for (auto& a : config.arguments.value) {
            argStrings.push_back(a);
        }
        vector<char*> argv;
        argv.reserve(argStrings.size() + 1);
        for (auto& a : argStrings) {
            argv.push_back(a.data());
        }
        argv.push_back(nullptr);

        uv_stdio_container_t stdio[3];
        stdio[0].flags = static_cast<uv_stdio_flags>(UV_CREATE_PIPE | UV_READABLE_PIPE);
        stdio[0].data.stream = reinterpret_cast<uv_stream_t*>(st->in->get());
        stdio[1].flags = static_cast<uv_stdio_flags>(UV_CREATE_PIPE | UV_WRITABLE_PIPE);
        stdio[1].data.stream = reinterpret_cast<uv_stream_t*>(st->out->get());
        stdio[2].flags = static_cast<uv_stdio_flags>(UV_CREATE_PIPE | UV_WRITABLE_PIPE);
        stdio[2].data.stream = reinterpret_cast<uv_stream_t*>(st->err->get());

        uv_process_options_t opts{};
        opts.exit_cb = &ProcState::onExit;
        opts.file = config.program.c_str();
        opts.args = argv.data();
        opts.cwd = config.working_dir ? config.working_dir->c_str() : nullptr;
        opts.stdio = stdio;
        opts.stdio_count = 3;

        int rc = uv_spawn(loop, st->proc->get(), &opts);
        if (rc < 0) {
            Warn("process error: FailedToStart ({})", uv_strerror(rc));
            closeTransientHandles();
            if (st->proc) {
                st->proc->Close();
                st->proc = nullptr;
            }
            emit SendEventField("error", Value::From(_Inst->_L, string_view("FailedToStart")));
            return;
        }
        st->running = true;
        st->outOpen = true;
        st->errOpen = true;
        st->inOpen = true;
        uv_read_start(reinterpret_cast<uv_stream_t*>(st->out->get()), &ProcState::allocBuf, &ProcState::onOutRead);
        uv_read_start(reinterpret_cast<uv_stream_t*>(st->err->get()), &ProcState::allocBuf, &ProcState::onErrRead);

        auto pid = st->proc->h.pid;
        auto s = st;
        st->loop->Post([s, pid]{
            auto* self = s->self;
            if (!self) {
                return;
            }
            self->Info("started (pid {})", pid);
            emit self->SendEventField("started", Value::From(self->_Inst->_L, int64_t(pid)));
            s->started = true;
            if (s->exitKnown) {
                self->maybeFinish();
            }
        });
    }

public:
    ProcessWorker(ProcessConfig conf, Instance* inst) :
        BinaryWorker(conf.binary.value_or(BinaryConfig{}), inst, "process")
    {
        config = std::move(conf);
        if (config.program.empty()) {
            Raise("Process: 'program' must not be empty");
        }
        st = std::shared_ptr<ProcState>(new ProcState);
        st->self = this;
        st->loop = _Inst->GetLoop();
        if (config.autostart.value) {
            launch();
        }
    }

    ~ProcessWorker() override {
        st->self = nullptr;
        closeTransientHandles();
    }

    void OnMsg(Value const& msg) override {
        if (config.binary) {
            BinaryWorker::OnMsg(msg);
            return;
        }
        if (!st->running) {
            Warn("stdin write ignored: process not running");
            return;
        }
        if (msg.IsString()) {
            writeStdin(msg.get<string_view>());
        } else if (msg.IsBytes()) {
            auto b = msg.get<Bytes>();
            writeStdin(string_view(reinterpret_cast<char const*>(b.data()), b.size()));
        } else {
            Warn("only strings/bytes can be written to stdin");
        }
    }

    Value Start(vector<Value> const&)                { launch(); return {}; }
    Value Terminate(vector<Value> const&)            { if (st->running && st->proc) uv_process_kill(st->proc->get(), SIGTERM); return {}; }
    Value Kill(vector<Value> const&)                 { if (st->running && st->proc) uv_process_kill(st->proc->get(), SIGKILL); return {}; }
    Value CloseStdin(vector<Value> const&)           { closeStdin(); return {}; }
    Value Pid(vector<Value> const&)                  { return Value::From(_Inst->_L, int64_t(st->running && st->proc ? st->proc->h.pid : 0)); }
    Value State(vector<Value> const&)                { return Value::From(_Inst->_L, string_view(st->running ? "running" : "not_running")); }

    Value Signal(vector<Value> const& a) {
        if (a.empty()) Raise("Signal(name_or_num): missing argument");
        auto& arg = a[0];
        int sig = 0;
        if (arg.IsNumber()) {
            sig = arg.get<int>();
        } else {
            auto name = string(arg.get<string_view>());
            for (auto& c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
            if (name.rfind("SIG", 0) == 0) name.erase(0, 3);
            static const std::map<string, int> names{
                {"INT", SIGINT},
                {"HUP", SIGHUP},
                {"TERM", SIGTERM},
                {"KILL", SIGKILL},
                {"QUIT", SIGQUIT},
#ifdef SIGUSR1
                {"USR1", SIGUSR1},
#endif
#ifdef SIGUSR2
                {"USR2", SIGUSR2},
#endif
            };
            if (auto it = names.find(name); it != names.end()) {
                sig = it->second;
            } else {
                try {
                    size_t pos = 0;
                    sig = std::stoi(name, &pos);
                    if (pos != name.size()) {
                        Raise("Signal: unknown signal name '{}'", name);
                    }
                } catch (std::exception&) {
                    Raise("Signal: unknown signal name '{}'", name);
                }
            }
        }
        if (!st->running || !st->proc) Raise("Signal: process not running");
        int rc = uv_process_kill(st->proc->get(), sig);
        if (rc < 0) Raise("Signal: kill({}, {}) failed: {}", st->proc->h.pid, sig, uv_strerror(rc));
        return {};
    }

    Value Write(vector<Value> const& a) {
        if (a.empty()) Raise("Write(data): missing data argument");
        auto& v = a[0];
        auto L = _Inst->_L;
        if (v.IsBytes()) {
            auto b = v.get<Bytes>();
            writeStdin(string_view(reinterpret_cast<char const*>(b.data()), b.size()));
            return Value::From(L, int64_t(b.size()));
        }
        auto s = v.get<string>();
        writeStdin(s);
        return Value::From(L, int64_t(s.size()));
    }

    void SendBinary(string_view buffer) override {
        writeStdin(buffer);
    }

    void Destroy() override {
        if (st->running && st->proc) {
            uv_process_kill(st->proc->get(), SIGTERM);
            if (!st->killTimer) {
                auto s = st;
                st->killTimer = st->loop->StartTimer(500, [s]{
                    s->killTimer = 0;
                    if (s->running && s->proc) {
                        uv_process_kill(s->proc->get(), SIGKILL);
                    }
                });
            }
        }
        Worker::Destroy();
    }
};

void builtin::workers::process(Instance* inst) {
    inst->RegisterWorker<ProcessWorker>("Process", {
        {"Start",      AsExtraMethod<&ProcessWorker::Start>},
        {"Write",      AsExtraMethod<&ProcessWorker::Write>},
        {"Terminate",  AsExtraMethod<&ProcessWorker::Terminate>},
        {"Kill",       AsExtraMethod<&ProcessWorker::Kill>},
        {"Signal",     AsExtraMethod<&ProcessWorker::Signal>},
        {"CloseStdin", AsExtraMethod<&ProcessWorker::CloseStdin>},
        {"Pid",        AsExtraMethod<&ProcessWorker::Pid>},
        {"State",      AsExtraMethod<&ProcessWorker::State>},
    });
    inst->RegisterSchema<ProcessConfig>("Process");

    inst->RegisterFunc("app_info", [](Instance* inst, vector<Value> const&) -> Value {
        auto L = inst->_L;
        auto res = Value::Map(L);
        char exe[4096];
        size_t size = sizeof(exe);
        if (uv_exepath(exe, &size) != 0) {
            size = 0;
        }
        fs::path p(string_view(exe, size));
        res.Set("executable", Value::From(L, string_view(exe, size)));
        res.Set("dir", Value::From(L, p.parent_path().string()));
        res.Set("name", Value::From(L, p.filename().string()));
        res.Set("pid", Value::From(L, int64_t(uv_os_getpid())));
        res.Set("qt_version", Value::From(L, string_view(radapter::GUI ? "6" : "")));
        return res;
    });
}

}
