#include "radapter/radapter.hpp"
#include "radapter/async_helpers.hpp"
#include "radapter/loop.hpp"
#include "radapter/json.hpp"
#include "builtin.hpp"
#include <curl/curl.h>
#include <map>
#include <set>

namespace radapter::http {

enum HttpResponseFormat {
    raw,
    json,
    text,
};

RAD_DESCRIBE(HttpResponseFormat) {
    MEMBER("raw", raw);
    MEMBER("json", json);
    MEMBER("text", text);
}

struct HttpConfig : WorkerConfig {
    WithDefault<string> base_url = "";
    WithDefault<string> user_agent = "radapter";
    WithDefault<bool> follow_redirects = true;
    WithDefault<unsigned> timeout_ms = 30000u;
    WithDefault<HttpResponseFormat> response_format = text;
    WithDefault<string> cert_file = "";
    WithDefault<string> key_file = "";
};

RAD_DESCRIBE(HttpConfig) {
    PARENT(WorkerConfig);
    RAD_MEMBER(base_url);
    RAD_MEMBER(user_agent);
    RAD_MEMBER(follow_redirects);
    RAD_MEMBER(timeout_ms);
    RAD_MEMBER(response_format);
    RAD_MEMBER(cert_file);
    RAD_MEMBER(key_file);
}

struct CurlGlobal {
    CurlGlobal() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
    }
};

static string valueToString(Value const& v) {
    auto L = v.Lua();
    v.Push(L);
    auto sv = builtin::help::toSV(L, -1);
    string s(sv);
    lua_pop(L, 1);
    return s;
}

static bool isValidUtf8(string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { i++; continue; }
        int n = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
        else return false;
        if (i + size_t(n) >= s.size()) return false;
        for (int k = 1; k <= n; ++k) {
            unsigned char cc = static_cast<unsigned char>(s[i + size_t(k)]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (n == 1 && cp < 0x80) return false;
        if (n == 2 && cp < 0x800) return false;
        if (n == 3 && cp < 0x10000) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += size_t(n) + 1;
    }
    return true;
}

static string urlEncode(string_view s) {
    auto* esc = curl_easy_escape(nullptr, s.data(), int(s.size()));
    if (!esc) {
        Raise("url encode failed");
    }
    string out(esc);
    curl_free(esc);
    return out;
}

struct EncodedBody {
    vector<uint8_t> data;
    string contentType;
};

static EncodedBody encodeBody(Value const& body) {
    EncodedBody out;
    if (!body.IsValid() || body.IsNil()) {
        return out;
    }
    if (body.IsBytes()) {
        out.data = body.get<Bytes>().bytes;
        return out;
    }
    if (body.IsString()) {
        auto s = body.get<string>();
        out.data.assign(s.begin(), s.end());
        return out;
    }
    if (body.IsTable()) {
        out.contentType = "application/json";
        auto s = JsonOf(body);
        out.data.assign(s.begin(), s.end());
        return out;
    }
    auto s = valueToString(body);
    out.data.assign(s.begin(), s.end());
    return out;
}

static Value decodeBody(lua_State* L, string const& data, HttpResponseFormat format) {
    if (format == raw) {
        return Value::From(L, Bytes(string_view(data)));
    }
    if (format == text) {
        if (isValidUtf8(data)) {
            return Value::From(L, string_view(data));
        }
        return Value::From(L, Bytes(string_view(data)));
    }
    if (data.empty()) {
        return Value{L};
    }
    return ParseJson(L, data);
}

static string resolveUrl(string const& base, string const& url) {
    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) {
        return url;
    }
    if (base.empty()) {
        return url;
    }
    if (url.empty()) {
        return base;
    }
    auto schemeEnd = base.find("://");
    if (url[0] == '/') {
        if (schemeEnd != string::npos) {
            auto pathStart = base.find('/', schemeEnd + 3);
            if (pathStart != string::npos) {
                return base.substr(0, pathStart) + url;
            }
        }
        auto trimmed = base;
        while (!trimmed.empty() && trimmed.back() == '/') {
            trimmed.pop_back();
        }
        return trimmed + url;
    }
    auto slash = base.rfind('/');
    if (slash != string::npos && (schemeEnd == string::npos || slash > schemeEnd + 2)) {
        return base.substr(0, slash + 1) + url;
    }
    return base + "/" + url;
}

struct Req;

struct HttpImpl {
    Instance* inst = nullptr;
    Loop* loop = nullptr;
    CURLM* multi = nullptr;
    std::unordered_map<int, Loop::Id> polls;
    Loop::Id timer = 0;
    std::set<Req*> active;

    void action(int sockfd, int events);
    void checkDone();
};

struct Req {
    HttpImpl* impl = nullptr;
    CURL* easy = nullptr;
    curl_slist* headers = nullptr;
    fut::Promise<Value> promise;
    vector<uint8_t> data;
    string body;
    std::map<string, string> respHeaders;
    HttpResponseFormat format = text;
    char errbuf[CURL_ERROR_SIZE]{};
};

static size_t onBody(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* req = static_cast<Req*>(userdata);
    req->body.append(ptr, size * nmemb);
    return size * nmemb;
}

static size_t onHeader(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* req = static_cast<Req*>(userdata);
    size_t len = size * nmemb;
    string_view line(ptr, len);
    if (line.rfind("HTTP/", 0) == 0) {
        req->respHeaders.clear();
        return len;
    }
    auto colon = line.find(':');
    if (colon != string_view::npos) {
        auto name = line.substr(0, colon);
        auto value = line.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
            value.remove_prefix(1);
        }
        while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ' || value.back() == '\t')) {
            value.remove_suffix(1);
        }
        req->respHeaders[string(name)] = string(value);
    }
    return len;
}

static int onSocket(CURL* easy, curl_socket_t s, int what, void* userp, void* socketp) {
    (void)easy;
    (void)socketp;
    auto* d = static_cast<HttpImpl*>(userp);
    auto it = d->polls.find(int(s));
    if (what == CURL_POLL_REMOVE) {
        if (it != d->polls.end()) {
            d->loop->StopPoll(it->second);
            d->polls.erase(it);
        }
        return 0;
    }
    int events = 0;
    if (what == CURL_POLL_IN || what == CURL_POLL_INOUT) {
        events |= Loop::Read;
    }
    if (what == CURL_POLL_OUT || what == CURL_POLL_INOUT) {
        events |= Loop::Write;
    }
    if (it != d->polls.end()) {
        d->loop->UpdatePoll(it->second, events);
        return 0;
    }
    auto id = d->loop->StartPoll(int(s), events, [d](int sock, int status, int revents) {
        int ev = 0;
        if (status < 0) {
            ev |= CURL_CSELECT_ERR;
        } else {
            if (revents & Loop::Read) {
                ev |= CURL_CSELECT_IN;
            }
            if (revents & Loop::Write) {
                ev |= CURL_CSELECT_OUT;
            }
        }
        d->action(sock, ev);
    });
    d->polls[int(s)] = id;
    return 0;
}

static int onTimer(CURLM* multi, long timeout_ms, void* userp) {
    (void)multi;
    auto* d = static_cast<HttpImpl*>(userp);
    if (d->timer) {
        d->loop->StopTimer(d->timer);
        d->timer = 0;
    }
    if (timeout_ms >= 0) {
        d->timer = d->loop->StartTimer(uint64_t(timeout_ms), [d]{
            d->timer = 0;
            d->action(CURL_SOCKET_TIMEOUT, 0);
        });
    }
    return 0;
}

void HttpImpl::action(int sockfd, int events) {
    if (!multi) {
        return;
    }
    int running = 0;
    curl_multi_socket_action(multi, sockfd, events, &running);
    checkDone();
}

void HttpImpl::checkDone() {
    CURLMsg* msg = nullptr;
    int left = 0;
    while ((msg = curl_multi_info_read(multi, &left))) {
        if (msg->msg != CURLMSG_DONE) {
            continue;
        }
        auto* easy = msg->easy_handle;
        Req* req = nullptr;
        curl_easy_getinfo(easy, CURLINFO_PRIVATE, &req);
        if (!req) {
            continue;
        }
        long status = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
        auto result = msg->data.result;
        active.erase(req);
        curl_multi_remove_handle(multi, easy);
        curl_easy_cleanup(easy);
        if (req->headers) {
            curl_slist_free_all(req->headers);
            req->headers = nullptr;
        }
        try {
            if (result != CURLE_OK) {
                string err = req->errbuf[0] ? string(req->errbuf) : string(curl_easy_strerror(result));
                Raise("{}", err);
            }
            auto L = inst->_L;
            auto res = Value::Map(L);
            res.Set("status", Value::From(L, int64_t(status)));
            auto hs = Value::Map(L);
            for (auto& [k, v] : req->respHeaders) {
                hs.Set(k, Value::From(L, v));
            }
            res.Set("headers", hs);
            res.Set("body", decodeBody(L, req->body, req->format));
            req->promise(res);
        } catch (...) {
            req->promise(std::current_exception());
        }
        delete req;
    }
}

class Http : public Worker {
    HttpConfig config;
    std::shared_ptr<HttpImpl> d;

    std::shared_ptr<HttpImpl> makeImpl() {
        auto impl = std::shared_ptr<HttpImpl>(new HttpImpl);
        impl->inst = _Inst;
        impl->loop = _Inst->GetLoop();
        impl->multi = curl_multi_init();
        if (!impl->multi) {
            Raise("curl_multi_init failed");
        }
        curl_multi_setopt(impl->multi, CURLMOPT_SOCKETFUNCTION, &onSocket);
        curl_multi_setopt(impl->multi, CURLMOPT_SOCKETDATA, impl.get());
        curl_multi_setopt(impl->multi, CURLMOPT_TIMERFUNCTION, &onTimer);
        curl_multi_setopt(impl->multi, CURLMOPT_TIMERDATA, impl.get());
        return impl;
    }

    void shutdown() {
        if (!d) {
            return;
        }
        auto impl = std::move(d);
        for (auto* req : impl->active) {
            curl_multi_remove_handle(impl->multi, req->easy);
            curl_easy_cleanup(req->easy);
            if (req->headers) {
                curl_slist_free_all(req->headers);
            }
            delete req;
        }
        impl->active.clear();
        if (impl->timer) {
            impl->loop->StopTimer(impl->timer);
            impl->timer = 0;
        }
        for (auto& [fd, id] : impl->polls) {
            (void)fd;
            impl->loop->StopPoll(id);
        }
        impl->polls.clear();
        if (impl->multi) {
            curl_multi_cleanup(impl->multi);
            impl->multi = nullptr;
        }
    }

    Future<Value> request(string method, string url, Value body, Value opts) {
        string target = resolveUrl(config.base_url.value, url);
        if (opts.IsValid() && opts.IsTable()) {
            auto q = opts.Get("query");
            if (q.IsValid() && q.IsTable()) {
                auto fields = q.Fields();
                if (!fields.empty()) {
                    target += target.find('?') == string::npos ? "?" : "&";
                    bool first = true;
                    for (auto& [k, v] : fields) {
                        if (!first) {
                            target += "&";
                        }
                        first = false;
                        target += urlEncode(k) + "=" + urlEncode(valueToString(v));
                    }
                }
            }
        }
        auto enc = encodeBody(body);
        auto format = config.response_format.value;
        unsigned timeout = config.timeout_ms.value;
        if (opts.IsValid() && opts.IsTable()) {
            if (auto f = opts.Get("format"); f.IsValid() && !f.IsNil()) {
                Parse(format, f);
            }
            if (auto t = opts.Get("timeout_ms"); t.IsValid() && !t.IsNil()) {
                timeout = t.get<unsigned>();
            }
        }

        auto* req = new Req;
        req->impl = d.get();
        req->format = format;
        req->data = std::move(enc.data);
        req->easy = curl_easy_init();
        if (!req->easy) {
            delete req;
            Raise("curl_easy_init failed");
        }
        auto fut = req->promise.GetFuture();

        auto* easy = req->easy;
        curl_easy_setopt(easy, CURLOPT_PRIVATE, req);
        curl_easy_setopt(easy, CURLOPT_URL, target.c_str());
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, req->errbuf);
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &onBody);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, req);
        curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &onHeader);
        curl_easy_setopt(easy, CURLOPT_HEADERDATA, req);
        curl_easy_setopt(easy, CURLOPT_USERAGENT, config.user_agent.value.c_str());
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, config.follow_redirects.value ? 1L : 0L);
        if (!config.cert_file.value.empty()) {
            curl_easy_setopt(easy, CURLOPT_SSLCERT, config.cert_file.value.c_str());
        }
        if (!config.key_file.value.empty()) {
            curl_easy_setopt(easy, CURLOPT_SSLKEY, config.key_file.value.c_str());
        }
        if (timeout) {
            curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, long(timeout));
        }

        curl_slist* list = nullptr;
        list = curl_slist_append(list, "Expect:");
        if (!enc.contentType.empty()) {
            list = curl_slist_append(list, ("Content-Type: " + enc.contentType).c_str());
        }
        if (opts.IsValid() && opts.IsTable()) {
            auto hdrs = opts.Get("headers");
            if (hdrs.IsValid() && hdrs.IsTable()) {
                for (auto& [k, v] : hdrs.Fields()) {
                    list = curl_slist_append(list, (k + ": " + valueToString(v)).c_str());
                }
            }
        }
        req->headers = list;
        if (list) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, list);
        }

        if (method == "HEAD") {
            curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
        } else {
            if (method != "GET") {
                curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method.c_str());
            }
            bool withBody = !req->data.empty() || method == "POST" || method == "PUT" || method == "PATCH";
            if (withBody) {
                curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(req->data.size()));
                curl_easy_setopt(easy, CURLOPT_POSTFIELDS, req->data.empty() ? "" : reinterpret_cast<char*>(req->data.data()));
            }
        }

        Info("{} {}", method, target);
        d->active.insert(req);
        CURLMcode rc = curl_multi_add_handle(d->multi, easy);
        if (rc != CURLM_OK) {
            d->active.erase(req);
            delete req;
            Raise("curl_multi_add_handle failed: {}", curl_multi_strerror(rc));
        }
        d->action(CURL_SOCKET_TIMEOUT, 0);
        return fut;
    }

public:
    Http(HttpConfig conf, Instance* inst) :
        Worker(inst, EnsureName(conf, conf.base_url.value.empty()
                                     ? string_view("http") : string_view(conf.base_url.value)), "http")
    {
        static CurlGlobal curlGlobal;
        (void)curlGlobal;
        config = std::move(conf);
        d = makeImpl();
    }

    ~Http() override {
        shutdown();
    }

    void Destroy() override {
        shutdown();
        Worker::Destroy();
    }

    // url is posted to base_url (or used as-is) as the request body via the configured method.
    void OnMsg(Value const& msg) override {
        if (!msg.IsValid()) return;
        request("POST", {}, msg, Value{})
            .CatchSync([this, ref = QPointer(this)](std::exception& e){
                if (!ref) return;
                Error("request failed: {}", e.what());
            });
    }

    // Parse the (body?, opts?, callback?) tail shared by all verb methods.
    // For verbs without a body, pass hasBody=false.
    Value invoke(string_view method, vector<Value> const& args, bool hasBody) {
        if (args.empty()) {
            Raise("Http {}: url expected", method);
        }
        string url = args[0].get<string>();
        Value body;
        Value opts;
        LuaFunction cb;
        size_t idx = 1;
        if (hasBody && idx < args.size() && !args[idx].IsFunction()) {
            body = args[idx++];
        }
        if (idx < args.size() && args[idx].IsMap()) {
            opts = args[idx++];
        }
        if (idx < args.size()) {
            if (!args[idx].IsFunction()) {
                Raise("Http {}: callback must be a function", method);
            }
            cb = LuaFunction(args[idx]);
        }
        auto fut = request(string(method), url, body, opts);
        if (cb) {
            ResolveLuaCallback(this, fut, cb);
            return {};
        }
        return MakeLuaPromise(this, fut);
    }

    Value Get(vector<Value> const& args)     { return invoke("GET", args, false); }
    Value Post(vector<Value> const& args)    { return invoke("POST", args, true); }
    Value Put(vector<Value> const& args)     { return invoke("PUT", args, true); }
    Value Patch(vector<Value> const& args)   { return invoke("PATCH", args, true); }
    Value Delete(vector<Value> const& args)  { return invoke("DELETE", args, false); }
    Value Head(vector<Value> const& args)    { return invoke("HEAD", args, false); }
    Value Options(vector<Value> const& args) { return invoke("OPTIONS", args, false); }
};

}

void radapter::builtin::workers::http(radapter::Instance* inst) {
    inst->RegisterWorker<http::Http>("Http", {
        {"Get", AsExtraMethod<&http::Http::Get>},
        {"Post", AsExtraMethod<&http::Http::Post>},
        {"Put", AsExtraMethod<&http::Http::Put>},
        {"Patch", AsExtraMethod<&http::Http::Patch>},
        {"Delete", AsExtraMethod<&http::Http::Delete>},
        {"Head", AsExtraMethod<&http::Http::Head>},
        {"Options", AsExtraMethod<&http::Http::Options>},
    });
    inst->RegisterSchema<http::HttpConfig>("Http");
}
