#pragma once
#include "bridge.hpp"
#include <QJSValue>
#include <QMetaObject>
#include <QPointF>
#include <QPointer>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <memory>
#include <unordered_map>
#include <vector>

class QObject;
class QQmlEngine;
class QQuickItem;
class QQuickWindow;
class QQmlComponent;
class QQmlContext;
class QQmlPropertyMap;

namespace radapter::gui {

class GuiModel;
class GuiInstanceProxy;
class TagsProxy;
class RecordFilter;
class LuaCallProxy;
class JsCallProxy;

// One QML{} worker's Qt-side objects; created and destroyed on the Qt thread.
struct QmlView {
    uint64_t id = 0;
    QQmlComponent* creator = nullptr;
    QObject* root = nullptr;
    GuiModel* model = nullptr;
    GuiInstanceProxy* proxy = nullptr;
    QQmlContext* ctx = nullptr;
    TagsProxy* tags = nullptr;
    QQmlPropertyMap* quality = nullptr;

    QmlView() = default;
    QmlView(QmlView const&) = delete;
    ~QmlView();
};

// QML_Tester worker state; lives on the Qt thread.
struct TesterState {
    QPointer<QQuickWindow> curWindow;
    QPointer<QQuickItem> curItem;
    Qt::MouseButtons buttons = Qt::NoButton;
    QPointF hoverPos;
};

struct TagSnapshot {
    QVariantMap values;
    QVariantMap quality;
};

// The Qt-side state of one Instance (created lazily on the Qt thread, keyed by
// the instance session's id). Everything in here is touched only on the Qt thread.
struct UiSession {
    uint64_t id = 0;
    SessionPtr session;
    std::shared_ptr<QQmlEngine> engine;
    LuaCallProxy* luaCalls = nullptr;
    JsCallProxy* jsCalls = nullptr;
    std::unordered_map<uint64_t, std::unique_ptr<QmlView>> views;
    std::unordered_map<uint64_t, std::unique_ptr<TesterState>> testers;
    // non-window QQuickItem roots from QML{} workers with an Item-rooted QML
    // file; QML_Tester searches these when there is no QQuickWindow
    std::vector<QPointer<QQuickItem>> items;
    RecordFilter* recordFilter = nullptr;
    QString recordingPath;
    bool recordingSaved = false;
    QJSValue _fnFactory;
    QJSValue _jsInvoker;
    // the JS functions Lua may call, keyed by the token a JsFnToken carries
    std::unordered_map<uint64_t, QJSValue> jsFns;
    uint64_t _nextJsFn = 1;
    std::vector<QMetaObject::Connection> connections;

    explicit UiSession(SessionPtr s);
    ~UiSession();

    QQmlEngine* Engine();
    QmlView* View(uint64_t id);
    TesterState& Tester(uint64_t id);
    // Qt thread: the JS function that calls the Lua callable behind `token`
    QJSValue MakeFunction(uint64_t token);

    // Qt thread: keep a JS callable for Lua and return its token
    uint64_t RegisterJsCall(QJSValue const& fn);
    // Qt thread: drop the callable behind `token`
    void ReleaseJsCall(uint64_t token);
    // Qt thread: call the JS function behind `token` with the JSON-encoded argument
    // array; `done` receives the JSON-encoded result or an error message
    void InvokeJsCall(uint64_t token, QString const& argsJson,
                      fut::MoveFunc<void(string, string)> done);

    void StartRecording(QString const& path);
    void StartRecordFilter();
    QVariantList StopRecordFilter();
    void SaveRecording();
    void RecordNote(QVariant const& data);
};

// Qt thread: a value from QML reduced to plain data. A JS callable cannot be reduced,
// so it is registered with `ui` and crosses as a JsFnToken instead (null `ui` rejects
// it: there is then nothing to own it).
QVariant PlainVariant(QVariant const& v, UiSession* ui);
QVariant PlainVariant(QJSValue const& js, UiSession* ui, int depth = 0);

// Qt thread: replace Lua callable tokens with JS functions of this session's engine
QVariant MaterializeForQml(QVariant const& v, UiSession& ui);

// Qt thread only:
UiSession* FindUi(uint64_t id);
// nullptr when the session was already killed and has no state yet
UiSession* FindOrCreateUi(SessionPtr const& session);
UiSession& UiFor(SessionPtr const& session);
void DestroyUi(uint64_t id);
void SaveRecordingFor(SessionPtr const& session);
void DestroyView(SessionPtr const& session, uint64_t viewId);
void ApplyViewTag(SessionPtr const& session, uint64_t viewId, QString const& name,
                  QVariant const& value, QString const& quality);

void ReplayFile(QString const& path, double speed);

void RegisterQmlWorker(Instance* inst);
void RegisterQmlTester(Instance* inst);

}
