#include "radapter/radapter.hpp"
#include "radapter/loop.hpp"
#include "builtin.hpp"
#include "../../uv.hpp"
#include "../binary_worker.hpp"
#include "../../utils.hpp"
#include <uv.h>
#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#endif

namespace radapter {

class StdioWorker final : public BinaryWorker
{
    struct State;
    struct StreamHolder;
    struct WriteReq;
    struct FileRead;
    struct FsWrite;

    vector<uint8_t> buffer;
    std::shared_ptr<State> state;

public:
    StdioWorker(BinaryConfig conf, Instance* inst);
    ~StdioWorker() override;
    void SendBinary(string_view buff) override;

private:
    void Feed(char const* data, size_t size);
    void OnInputClosed();
    void OnInputError(int err);
};

struct StdioWorker::StreamHolder {
    uv_tty_t tty{};
    uv_pipe_t pipe{};
    uv_tcp_t tcp{};
    uv_stream_t* stream = nullptr;
    std::shared_ptr<State> state;
};

struct StdioWorker::WriteReq {
    uv_write_t req{};
    char* data = nullptr;
    std::shared_ptr<State> state;
};

struct StdioWorker::FileRead {
    uv_fs_t req{};
    char buf[64 * 1024];
    std::shared_ptr<State> state;
};

struct StdioWorker::FsWrite {
    uv_fs_t req{};
    std::shared_ptr<State> state;
};

struct StdioWorker::State : std::enable_shared_from_this<State> {
    StdioWorker* owner = nullptr;
    uv_loop_t* uv = nullptr;
    int inFd = 0;
    int outFd = 1;
    StreamHolder* in = nullptr;
    StreamHolder* out = nullptr;
    bool detached = false;
    bool closingOut = false;
    bool outIsFile = false;
    bool readingFile = false;
    bool fileWriting = false;
    size_t fileOffset = 0;
    std::string fileCurrent;
    std::deque<std::string> fileQueue;

    State(StdioWorker* w, uv_loop_t* loop) : owner(w), uv(loop) {}

    static void onAlloc(uv_handle_t*, size_t suggested, uv_buf_t* buf) {
        auto n = std::max<size_t>(suggested, 4096);
        buf->base = new char[n];
        buf->len = n;
    }

    static void onRead(uv_stream_t* stream, ssize_t nread, uv_buf_t const* buf) {
        auto* holder = static_cast<StreamHolder*>(stream->data);
        auto st = holder->state;
        if (nread > 0) {
            if (auto* w = st->owner) {
                w->Feed(buf->base, size_t(nread));
            }
        } else if (nread < 0) {
            uv_read_stop(stream);
            if (auto* w = st->owner) {
                if (nread == UV_EOF) {
                    w->OnInputClosed();
                } else {
                    w->OnInputError(int(nread));
                }
            }
        }
        delete[] buf->base;
    }

    static void onStreamClose(uv_handle_t* h) {
        delete static_cast<StreamHolder*>(h->data);
    }

    static void onWrite(uv_write_t* req, int status) {
        auto* w = static_cast<WriteReq*>(req->data);
        auto st = w->state;
        if (status < 0 && status != UV_ECANCELED) {
            if (auto* o = st->owner) {
                o->Warn("stdout write error: {}", uv_strerror(status));
            }
        }
        delete[] w->data;
        delete w;
        st->MaybeCloseOutput();
    }

    static void onFileRead(uv_fs_t* req) {
        auto* r = static_cast<FileRead*>(req->data);
        auto st = r->state;
        auto n = int(req->result);
        uv_fs_req_cleanup(req);
        if (n > 0) {
            if (auto* w = st->owner) {
                w->Feed(r->buf, size_t(n));
            }
            st->IssueFileRead();
        } else {
            st->readingFile = false;
            if (auto* w = st->owner) {
                if (n == 0) {
                    w->OnInputClosed();
                } else {
                    w->OnInputError(n);
                }
            }
        }
        delete r;
    }

    static void onFileWrite(uv_fs_t* req) {
        auto* w = static_cast<FsWrite*>(req->data);
        auto st = w->state;
        auto n = int(req->result);
        uv_fs_req_cleanup(req);
        delete w;
        st->FileWriteDone(n);
    }

    static uv_os_sock_t AsSocket(int fd) {
#ifdef _WIN32
        return reinterpret_cast<uv_os_sock_t>(_get_osfhandle(fd));
#else
        return fd;
#endif
    }

    StreamHolder* Open(int fd, uv_handle_type type) {
        auto* h = new StreamHolder;
        h->state = shared_from_this();
        int rc;
        if (type == UV_TTY) {
            rc = uv_tty_init(uv, &h->tty, fd, 0);
            h->stream = reinterpret_cast<uv_stream_t*>(&h->tty);
        } else if (type == UV_TCP) {
            rc = uv_tcp_init(uv, &h->tcp);
            h->stream = reinterpret_cast<uv_stream_t*>(&h->tcp);
            if (rc == 0) {
                rc = uv_tcp_open(&h->tcp, AsSocket(fd));
            }
        } else {
            rc = uv_pipe_init(uv, &h->pipe, 0);
            h->stream = reinterpret_cast<uv_stream_t*>(&h->pipe);
            if (rc == 0) {
                rc = uv_pipe_open(&h->pipe, fd);
            }
        }
        if (rc < 0) {
            delete h;
            if (owner) {
                owner->Warn("stdin/stdout handle init failed: {}", uv_strerror(rc));
            }
            return nullptr;
        }
        h->stream->data = h;
        return h;
    }

    void CloseInput() {
        if (!in) {
            return;
        }
        auto* h = in;
        in = nullptr;
        uv_read_stop(h->stream);
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(h->stream))) {
            uv_close(reinterpret_cast<uv_handle_t*>(h->stream), onStreamClose);
        }
    }

    void CloseOutput() {
        if (!out) {
            return;
        }
        auto* h = out;
        out = nullptr;
        if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(h->stream))) {
            uv_close(reinterpret_cast<uv_handle_t*>(h->stream), onStreamClose);
        }
    }

    void MaybeCloseOutput() {
        if (!closingOut || !out) {
            return;
        }
        if (out->stream->write_queue_size == 0) {
            CloseOutput();
        }
    }

    void IssueFileRead() {
        if (!readingFile || detached) {
            return;
        }
        auto* r = new FileRead;
        r->state = shared_from_this();
        r->req.data = r;
        uv_buf_t buf = uv_buf_init(r->buf, sizeof(r->buf));
        int rc = uv_fs_read(uv, &r->req, inFd, &buf, 1, -1, onFileRead);
        if (rc < 0) {
            delete r;
            readingFile = false;
            if (owner) {
                owner->Warn("stdin read error: {}", uv_strerror(rc));
            }
        }
    }

    void IssueFileWrite() {
        auto* w = new FsWrite;
        w->state = shared_from_this();
        w->req.data = w;
        uv_buf_t buf = uv_buf_init(fileCurrent.data() + fileOffset,
            unsigned(fileCurrent.size() - fileOffset));
        int rc = uv_fs_write(uv, &w->req, outFd, &buf, 1, -1, onFileWrite);
        if (rc < 0) {
            delete w;
            if (owner) {
                owner->Warn("stdout write error: {}", uv_strerror(rc));
            }
            fileCurrent.clear();
            fileOffset = 0;
            fileWriting = false;
            StartNextFileWrite();
        }
    }

    void StartNextFileWrite() {
        if (fileWriting || fileQueue.empty()) {
            return;
        }
        fileCurrent = std::move(fileQueue.front());
        fileQueue.pop_front();
        if (fileCurrent.empty()) {
            StartNextFileWrite();
            return;
        }
        fileOffset = 0;
        fileWriting = true;
        IssueFileWrite();
    }

    void FileWriteDone(int n) {
        if (n < 0) {
            if (owner) {
                owner->Warn("stdout write error: {}", uv_strerror(n));
            }
            fileCurrent.clear();
            fileOffset = 0;
            fileWriting = false;
            StartNextFileWrite();
            return;
        }
        fileOffset += size_t(n);
        if (fileOffset < fileCurrent.size()) {
            if (n == 0) {
                if (owner) {
                    owner->Warn("stdout write error: {}", uv_strerror(UV_EIO));
                }
                fileCurrent.clear();
                fileOffset = 0;
                fileWriting = false;
                StartNextFileWrite();
                return;
            }
            IssueFileWrite();
            return;
        }
        fileCurrent.clear();
        fileOffset = 0;
        fileWriting = false;
        StartNextFileWrite();
    }

    void Start() {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        auto inType = uv_guess_handle(inFd);
        if (inType == UV_FILE) {
            readingFile = true;
            IssueFileRead();
        } else if (IsStream(inType)) {
            in = Open(inFd, inType);
            if (in) {
                int rc = uv_read_start(in->stream, onAlloc, onRead);
                if (rc < 0) {
                    if (owner) {
                        owner->Warn("stdin read start failed: {}", uv_strerror(rc));
                    }
                    CloseInput();
                }
            }
        } else if (owner) {
            owner->Debug("stdin is not a stream or file; input disabled");
        }
        auto outType = uv_guess_handle(outFd);
        if (outType == UV_FILE) {
            outIsFile = true;
        } else if (IsStream(outType)) {
            out = Open(outFd, outType);
        } else if (owner) {
            owner->Debug("stdout is not a stream or file; output disabled");
        }
    }

    void Shutdown() {
        if (detached) {
            return;
        }
        detached = true;
        owner = nullptr;
        readingFile = false;
        CloseInput();
        if (out) {
            if (out->stream->write_queue_size == 0) {
                CloseOutput();
            } else {
                closingOut = true;
            }
        }
    }

    static bool IsStream(uv_handle_type t) {
        return t == UV_TTY || t == UV_NAMED_PIPE || t == UV_TCP;
    }

    void Write(string_view s) {
        if (s.empty()) {
            return;
        }
        if (out) {
            auto* w = new WriteReq;
            w->state = shared_from_this();
            w->data = new char[s.size()];
            std::memcpy(w->data, s.data(), s.size());
            uv_buf_t buf = uv_buf_init(w->data, unsigned(s.size()));
            w->req.data = w;
            int rc = uv_write(&w->req, out->stream, &buf, 1, onWrite);
            if (rc < 0) {
                if (owner) {
                    owner->Warn("stdout write error: {}", uv_strerror(rc));
                }
                delete[] w->data;
                delete w;
            }
        } else if (outIsFile) {
            fileQueue.emplace_back(s.data(), s.size());
            StartNextFileWrite();
        }
    }
};

StdioWorker::StdioWorker(BinaryConfig conf, Instance* inst) :
    BinaryWorker(EnsureName(conf, string_view("radapter.stdio")), inst, "stdio")
{
    state = std::make_shared<State>(this, UvLoop(_Inst->GetLoop()));
    state->Start();
}

StdioWorker::~StdioWorker()
{
    state->Shutdown();
}

void StdioWorker::Feed(char const* data, size_t size)
{
    auto* bytes = reinterpret_cast<uint8_t const*>(data);
    buffer.insert(buffer.end(), bytes, bytes + size);
    ReceiveBinary(buffer);
}

void StdioWorker::OnInputClosed()
{
    Info("stdin closed");
    SendEventField("closed", Value::From(_Inst->_L, true));
}

void StdioWorker::OnInputError(int err)
{
    Warn("stdin read error: {}", uv_strerror(err));
}

void StdioWorker::SendBinary(string_view buff)
{
    state->Write(buff);
}

void builtin::workers::stdio(Instance* inst) {
    inst->RegisterWorker<StdioWorker>("STDIO");
    inst->RegisterSchema<BinaryConfig>("STDIO");
}

}
