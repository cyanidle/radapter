#include "gui_state.hpp"
#include "qt_bridge.hpp"
#include "qt_compat.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QJSValue>
#include <QJsonDocument>
#include <QJSValueIterator>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QTimer>
#include <QQmlEngine>
#include <QWheelEvent>
#include <optional>
#include <unordered_map>

namespace radapter::gui {

QVariant PlainVariant(QJSValue const& js, UiSession* ui, int depth) {
    if (depth > 64) {
        Raise("Cannot pass a JS value from QML to Lua: nested too deep or cyclic");
    }
    if (js.isNull() || js.isUndefined()) {
        return {};
    }
    if (js.isCallable()) {
        if (!ui) {
            Raise("Cannot pass a JS function to Lua: the GUI session is gone");
        }
        return QVariant::fromValue(JsFnToken{ui->RegisterJsCall(js)});
    }
    if (js.isQObject()) {
        Raise("Cannot pass a QObject from QML to Lua");
    }
    if (js.isDate()) {
        Raise("Cannot pass a JS Date from QML to Lua");
    }
    if (js.isRegExp()) {
        Raise("Cannot pass a JS RegExp from QML to Lua");
    }
    if (js.isError()) {
        Raise("Cannot pass a JS Error from QML to Lua");
    }
    if (js.isArray()) {
        QVariantList out;
        auto length = js.property(QStringLiteral("length")).toInt();
        for (int i = 0; i < length; ++i) {
            out.push_back(PlainVariant(js.property(quint32(i)), ui, depth + 1));
        }
        return out;
    }
    if (js.isObject()) {
        QVariantMap out;
        QJSValueIterator it(js);
        while (it.hasNext()) {
            it.next();
            if (it.value().isUndefined()) {
                continue;
            }
            out.insert(it.name(), PlainVariant(it.value(), ui, depth + 1));
        }
        return out;
    }
    auto conv = js.toVariant();
    if (VariantTypeId(conv) == qMetaTypeId<QJSValue>()) {
        Raise("Cannot pass a QJSValue from QML to Lua");
    }
    return PlainVariant(conv, ui);
}

QVariant PlainVariant(QVariant const& v, UiSession* ui) {
    if (!v.isValid()) {
        return {};
    }
    auto id = VariantTypeId(v);
    if (id == QMetaType::QVariantMap || id == QMetaType::QVariantHash) {
        QVariantMap out;
        auto map = v.toMap();
        for (auto it = map.keyValueBegin(); it != map.keyValueEnd(); ++it) {
            out.insert((*it).first, PlainVariant((*it).second, ui));
        }
        return out;
    }
    if (id == QMetaType::QVariantList) {
        QVariantList out;
        for (auto const& item : v.toList()) {
            out.push_back(PlainVariant(item, ui));
        }
        return out;
    }
    if (VariantIs<QJSValue>(v)) {
        return PlainVariant(v.value<QJSValue>(), ui);
    }
    switch (id) {
    case QMetaType::Bool:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Short:
    case QMetaType::UShort:
    case QMetaType::SChar:
    case QMetaType::UChar:
    case QMetaType::Float:
    case QMetaType::Double:
    case QMetaType::QString:
    case QMetaType::QByteArray:
    case QMetaType::QChar:
    case QMetaType::QStringList:
        return v;
    default:
        // anything else (a QObject, a non-plain QJSValue) must not silently become nil
        // on the Lua side
        Raise("Cannot pass a {} from QML to Lua", VariantTypeName(v));
    }
}

static QString btnToStr(Qt::MouseButton b) {
    switch (b) {
    case Qt::RightButton:  return QStringLiteral("right");
    case Qt::MiddleButton: return QStringLiteral("middle");
    default:               return QStringLiteral("left");
    }
}

class RecordFilter : public QObject {
    Q_OBJECT
public:
    QVariantList events;
    QElapsedTimer timer;
    bool active = false;
    std::optional<QVariantMap> pendingMove;

    explicit RecordFilter() : QObject(nullptr) {
        auto* flusher = new QTimer(this);
        connect(flusher, &QTimer::timeout, this, [this]{ flushPendingMove(); });
        flusher->start(150);
    }

    ~RecordFilter() override {
        if (active) {
            qApp->removeEventFilter(this);
        }
    }

    void start() {
        qApp->installEventFilter(this);
        events = {};
        pendingMove.reset();
        timer.start();
        active = true;
    }

    QVariantList stop() {
        qApp->removeEventFilter(this);
        active = false;
        flushPendingMove();
        return events;
    }

    void addNote(QVariant const& data) {
        flushPendingMove();
        QVariantMap rec;
        rec["type"] = QStringLiteral("note");
        rec["t"] = qint64(timer.elapsed());
        rec["data"] = data;
        events.append(rec);
    }

    void flushPendingMove() {
        if (pendingMove) {
            events.append(*pendingMove);
            pendingMove.reset();
        }
    }

protected:
    bool eventFilter(QObject* obj, QEvent* event) override {
        if (!active) return false;
        auto t = event->type();
        if (t != QEvent::MouseButtonPress && t != QEvent::MouseButtonRelease &&
            t != QEvent::MouseMove && t != QEvent::KeyPress && t != QEvent::KeyRelease &&
            t != QEvent::Wheel) {
            return false;
        }
        auto* qw = qobject_cast<QQuickWindow*>(obj);
        if (!qw) return false;

        auto elapsed = timer.elapsed();
        // mouse moves collapse to the last position before any non-move event
        if (t == QEvent::MouseMove) {
            auto* me = static_cast<QMouseEvent*>(event);
            QVariantMap rec;
            rec["t"] = qint64(elapsed);
            rec["type"] = QStringLiteral("mouseMove");
            rec["x"] = EventLocalPos(me).x();
            rec["y"] = EventLocalPos(me).y();
            pendingMove = rec;
            return false;
        }
        flushPendingMove();

        switch (t) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease: {
            auto* me = static_cast<QMouseEvent*>(event);
            QVariantMap rec;
            rec["t"] = qint64(elapsed);
            rec["type"] = t == QEvent::MouseButtonPress
                ? QStringLiteral("mousePress")
                : QStringLiteral("mouseRelease");
            rec["x"] = EventLocalPos(me).x();
            rec["y"] = EventLocalPos(me).y();
            rec["btn"] = btnToStr(me->button());
            events.append(rec);
            break;
        }
        case QEvent::KeyPress:
        case QEvent::KeyRelease: {
            auto* ke = static_cast<QKeyEvent*>(event);
            QVariantMap rec;
            rec["t"] = qint64(elapsed);
            rec["type"] = t == QEvent::KeyPress
                ? QStringLiteral("keyPress") : QStringLiteral("keyRelease");
            rec["key"] = ke->key();
            rec["mods"] = int(ke->modifiers());
            if (!ke->text().isEmpty())
                rec["text"] = ke->text();
            events.append(rec);
            break;
        }
        case QEvent::Wheel: {
            auto* we = static_cast<QWheelEvent*>(event);
            QVariantMap rec;
            rec["t"] = qint64(elapsed);
            rec["type"] = QStringLiteral("wheel");
            rec["x"] = WheelEventPos(we).x();
            rec["y"] = WheelEventPos(we).y();
            rec["delta"] = we->angleDelta().y();
            events.append(rec);
            break;
        }
        default: break;
        }
        return false;
    }
};

namespace {
std::unordered_map<uint64_t, std::unique_ptr<UiSession>> g_ui;
}

// The Qt-side half of a Lua callable handed to QML: JS calls the function it created
// for a token, the call runs on the instance loop, and the promise settles here.
class LuaCallProxy : public QObject {
    Q_OBJECT
public:
    explicit LuaCallProxy(SessionPtr session) : _session(std::move(session)) {}

    Q_INVOKABLE void invoke(qulonglong token, QString argsJson, QJSValue resolve, QJSValue reject) {
        auto callId = _nextCall++;
        _pending.emplace(callId, Pending{std::move(resolve), std::move(reject)});
        auto session = _session;
        auto args = QStringToStd(argsJson);
        session->Post([session, token, callId, args = std::move(args)]() mutable {
            InvokeLuaCall(session, token, std::move(args),
                [session, callId](string result, string error) {
                    PostQt([session, callId, result = std::move(result),
                            error = std::move(error)]() mutable {
                        if (auto* ui = FindUi(session->Id()); ui && ui->luaCalls) {
                            ui->luaCalls->settle(callId, std::move(result), std::move(error));
                        }
                    });
                });
        });
    }

    // Qt thread: the instance answered (or the call failed)
    void settle(uint64_t callId, string resultJson, string error) {
        auto it = _pending.find(callId);
        if (it == _pending.end()) {
            return;
        }
        auto resolve = std::move(it->second.resolve);
        auto reject = std::move(it->second.reject);
        _pending.erase(it);
        if (!error.empty()) {
            reject.call({QJSValue(QStringFromUtf8(error))});
            return;
        }
        resolve.call({QJSValue(QStringFromUtf8(resultJson))});
    }

private:
    struct Pending {
        QJSValue resolve;
        QJSValue reject;
    };
    SessionPtr _session;
    std::unordered_map<uint64_t, Pending> _pending;
    uint64_t _nextCall = 1;
};

UiSession::UiSession(SessionPtr s) : id(s->Id()), session(std::move(s)) {}

// The Qt-side half of a QML callable handed to Lua: the JS glue calls back here with
// the (possibly promised) result, which then travels to the instance loop.
class JsCallProxy : public QObject {
    Q_OBJECT
public:
    ~JsCallProxy() override {
        for (auto& pending : _pending) {
            pending.second(string{}, "QML session is gone");
        }
        _pending.clear();
    }

    uint64_t Begin(fut::MoveFunc<void(string, string)> done) {
        auto callId = _next++;
        _pending.emplace(callId, std::move(done));
        return callId;
    }

    Q_INVOKABLE void done(qulonglong callId, QString json, QString error) {
        auto it = _pending.find(uint64_t(callId));
        if (it == _pending.end()) {
            return;
        }
        auto cb = std::move(it->second);
        _pending.erase(it);
        cb(QStringToStd(json), QStringToStd(error));
    }

private:
    std::unordered_map<uint64_t, fut::MoveFunc<void(string, string)>> _pending;
    uint64_t _next = 1;
};

UiSession::~UiSession() {
    for (auto& c : connections) {
        QObject::disconnect(c);
    }
    delete recordFilter;
    recordFilter = nullptr;
    views.clear();
    testers.clear();
    items.clear();
    // JS handles die with their engine
    _fnFactory = QJSValue();
    _jsInvoker = QJSValue();
    jsFns.clear();
    engine.reset();
    // after the engine: nothing can call into a proxy once the JS heap is gone
    delete luaCalls;
    luaCalls = nullptr;
    delete jsCalls;
    jsCalls = nullptr;
}

// One materialized function: JavaScript owns this object, so the token is released
// exactly when the JS function it lives in becomes garbage (or with the session).
class LuaCallGuard : public QObject {
    Q_OBJECT
public:
    LuaCallGuard(SessionPtr session, LuaCallProxy* proxy, uint64_t token) :
        _session(std::move(session)), _proxy(proxy), _token(token)
    {}

    ~LuaCallGuard() {
        auto session = _session;
        session->Post([session, token = _token]{ ReleaseLuaCall(session, token); });
    }

    Q_INVOKABLE void invoke(QString argsJson, QJSValue resolve, QJSValue reject) {
        _proxy->invoke(_token, std::move(argsJson), std::move(resolve), std::move(reject));
    }

private:
    SessionPtr _session;
    LuaCallProxy* _proxy;
    uint64_t _token;
};

QJSValue UiSession::MakeFunction(uint64_t token) {
    auto* eng = Engine();
    if (!_fnFactory.isCallable()) {
        // the promise plumbing lives in JS: neither QVariant nor QJSValue carries a
        // Promise across the thread boundary, only the JSON-encoded payloads do
        _fnFactory = eng->evaluate(QStringLiteral(
            "(function(guard) {"
            "  return function() {"
            "    var args = Array.prototype.slice.call(arguments);"
            "    return new Promise(function(resolve, reject) {"
            "      guard.invoke(JSON.stringify(args),"
            "        function(json) { resolve(JSON.parse(json)); },"
            "        function(msg) { reject(new Error(msg)); });"
            "    });"
            "  };"
            "})"), QStringLiteral("radapter-function.js"));
    }
    if (!luaCalls) {
        luaCalls = new LuaCallProxy(session);
        QQmlEngine::setObjectOwnership(luaCalls, QQmlEngine::CppOwnership);
    }
    auto* guard = new LuaCallGuard(session, luaCalls, token);
    QQmlEngine::setObjectOwnership(guard, QQmlEngine::JavaScriptOwnership);
    return _fnFactory.call({eng->newQObject(guard)});
}

uint64_t UiSession::RegisterJsCall(QJSValue const& fn) {
    auto token = _nextJsFn++;
    jsFns.emplace(token, fn);
    return token;
}

void UiSession::ReleaseJsCall(uint64_t token) {
    jsFns.erase(token);
}

void UiSession::InvokeJsCall(uint64_t token, QString const& argsJson,
                             fut::MoveFunc<void(string, string)> done) {
    auto it = jsFns.find(token);
    if (it == jsFns.end()) {
        done(string{}, "QML function is gone");
        return;
    }
    if (!_jsInvoker.isCallable()) {
        auto* eng = Engine();
        jsCalls = new JsCallProxy;
        QQmlEngine::setObjectOwnership(jsCalls, QQmlEngine::CppOwnership);
        auto factory = eng->evaluate(QStringLiteral(
            "(function(proxy) {"
            "  return function(fn, argsJson, callId) {"
            "    function ok(value) {"
            "      try {"
            "        var json = JSON.stringify(value === undefined ? null : value);"
            "        proxy.done(callId, json === undefined ? 'null' : json, '');"
            "      } catch (err) { fail(err); }"
            "    }"
            "    function fail(err) {"
            "      proxy.done(callId, '', String((err && err.message) || err));"
            "    }"
            "    try {"
            "      Promise.resolve(fn.apply(null, JSON.parse(argsJson))).then(ok, fail);"
            "    } catch (err) { fail(err); }"
            "  };"
            "})"), QStringLiteral("radapter-js-call.js"));
        _jsInvoker = factory.call({eng->newQObject(jsCalls)});
        if (!_jsInvoker.isCallable()) {
            done(string{}, QStringToStd(_jsInvoker.toString()));
            return;
        }
    }
    auto callId = jsCalls->Begin(std::move(done));
    _jsInvoker.call({it->second, QJSValue(argsJson), QJSValue(double(callId))});
}

QVariant MaterializeForQml(QVariant const& v, UiSession& ui) {
    switch (VariantTypeId(v)) {
    case QMetaType::QVariantMap: {
        auto map = v.toMap();
        for (auto it = map.begin(); it != map.end(); ++it) {
            it.value() = MaterializeForQml(it.value(), ui);
        }
        return map;
    }
    case QMetaType::QVariantList: {
        auto list = v.toList();
        for (auto& item : list) {
            item = MaterializeForQml(item, ui);
        }
        return list;
    }
    default:
        break;
    }
    if (VariantIs<LuaFnToken>(v)) {
        return QVariant::fromValue(ui.MakeFunction(v.value<LuaFnToken>().id));
    }
    return v;
}

QQmlEngine* UiSession::Engine() {
    if (!engine) {
        engine = std::make_shared<QQmlEngine>();
        auto* eng = engine.get();
        auto s = session;
        // QML `Qt.quit()` emits these — route them to a cooperative radapter
        // shutdown on the instance loop instead of killing the app
        QObject::connect(eng, &QQmlEngine::quit, eng, [s]{
            s->Post([s]{
                if (auto* inst = s->Inst()) inst->Shutdown();
            });
        });
        QObject::connect(eng, &QQmlEngine::exit, eng, [s](int){
            s->Post([s]{
                if (auto* inst = s->Inst()) inst->Shutdown();
            });
        });
    }
    return engine.get();
}

QmlView* UiSession::View(uint64_t viewId) {
    auto it = views.find(viewId);
    return it == views.end() ? nullptr : it->second.get();
}

TesterState& UiSession::Tester(uint64_t testerId) {
    auto& slot = testers[testerId];
    if (!slot) {
        slot = std::make_unique<TesterState>();
    }
    return *slot;
}

void UiSession::StartRecording(QString const& path) {
    recordingPath = path;
    recordingSaved = false;
    StartRecordFilter();
}

void UiSession::StartRecordFilter() {
    if (!recordFilter) {
        recordFilter = new RecordFilter;
    }
    recordFilter->start();
}

QVariantList UiSession::StopRecordFilter() {
    if (!recordFilter || !recordFilter->active) {
        Raise("QML_Tester.record_stop: not recording");
    }
    return recordFilter->stop();
}

void UiSession::SaveRecording() {
    if (recordingPath.isEmpty() || recordingSaved || !recordFilter || !recordFilter->active) {
        return;
    }
    recordingSaved = true;
    try {
        auto evs = recordFilter->stop();
        auto data = QJsonDocument::fromVariant(QVariant::fromValue(evs))
                        .toJson(QJsonDocument::Indented);
        QFile f(recordingPath);
        if (!f.open(QIODevice::WriteOnly)) {
            Raise("QML_Tester: cannot write '{}'", recordingPath);
        }
        f.write(data);
    } catch (std::exception& e) {
        fmt::print(stderr, "# --gui-record: save error: {}\n", e.what());
    }
}

void UiSession::RecordNote(QVariant const& data) {
    if (recordFilter && recordFilter->active) {
        recordFilter->addNote(PlainVariant(data, this));
    }
}

UiSession* FindUi(uint64_t id) {
    auto it = g_ui.find(id);
    return it == g_ui.end() ? nullptr : it->second.get();
}

UiSession* FindOrCreateUi(SessionPtr const& session) {
    auto& slot = g_ui[session->Id()];
    if (!slot) {
        if (!session->Alive()) {
            return nullptr;
        }
        slot = std::make_unique<UiSession>(session);
    }
    return slot.get();
}

UiSession& UiFor(SessionPtr const& session) {
    auto* ui = FindOrCreateUi(session);
    if (!ui) {
        Raise("GUI session is gone");
    }
    return *ui;
}

void DestroyUi(uint64_t id) {
    g_ui.erase(id);
}

void SaveRecordingFor(SessionPtr const& session) {
    if (auto* ui = FindUi(session->Id())) {
        ui->SaveRecording();
    }
}

void DestroyView(SessionPtr const& session, uint64_t viewId) {
    if (auto* ui = FindUi(session->Id())) {
        ui->views.erase(viewId);
    }
}

}

#include "gui_state.moc"
