#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "builtin.hpp"
#include "../binary_worker.hpp"
#include "../../utils.hpp"
#include <cstdio>
#include <cstring>
#include <cerrno>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#include <fcntl.h>
#endif

namespace radapter {

class StdioWorker final : public BinaryWorker
{
    vector<uint8_t> buffer;
    Loop::Id watch = 0;

    void stopWatch() {
        if (!watch) {
            return;
        }
#ifdef _WIN32
        _Inst->GetLoop()->StopTimer(watch);
#else
        _Inst->GetLoop()->StopPoll(watch);
#endif
        watch = 0;
    }

    void doRead() {
        char buf[4096];
#ifdef _WIN32
        auto n = fread(buf, 1, sizeof(buf), stdin);
#else
        auto n = ::read(STDIN_FILENO, buf, sizeof(buf));
#endif
        if (n > 0) {
            buffer.insert(buffer.end(), buf, buf + n);
            ReceiveBinary(buffer);
        } else if (n == 0) {
            // EOF: the writer (typically a parent process) closed our stdin. Announce it on
            // the event channel so a child can self-terminate when its parent goes away.
            Info("stdin closed");
            stopWatch();
            SendEventField("closed", Value::From(_Inst->_L, true));
        } else {
#ifndef _WIN32
            if (detail::IsWouldBlock(errno)) {
                return;
            }
#endif
            Warn("stdin read error: {}", strerror(errno));
            stopWatch();
        }
    }

public:
    StdioWorker(BinaryConfig conf, Instance* inst) :
        BinaryWorker(EnsureName(conf, string_view("radapter.stdio")), inst, "stdio")
    {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
        _setmode(_fileno(stdout), _O_BINARY);
        watch = _Inst->GetLoop()->StartTimer(50, [this] {
            doRead();
        }, true);
#else
        fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
        watch = _Inst->GetLoop()->StartPoll(STDIN_FILENO, Loop::Read, [this](int, int status, int) {
            if (status < 0) {
                stopWatch();
                return;
            }
            doRead();
        });
#endif
    }

    ~StdioWorker() override {
        stopWatch();
    }

    void SendBinary(string_view buff) override {
#ifdef _WIN32
        auto written = fwrite(buff.data(), 1, buff.size(), stdout);
        fflush(stdout);
#else
        auto written = ::write(STDOUT_FILENO, buff.data(), buff.size());
#endif
        if (size_t(written) < buff.size()) {
            Warn("stdout write error: {}", strerror(errno));
        }
    }
};

void builtin::workers::stdio(Instance* inst) {
    inst->RegisterWorker<StdioWorker>("STDIO");
    inst->RegisterSchema<BinaryConfig>("STDIO");
}

}
