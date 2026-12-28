#include <radapter/radapter.hpp>
#include <radapter/logs.hpp>
#include <radapter/function.hpp>
#include <radapter/tags.hpp>
#include <radapter/utils.hpp>
#include "radapter/async_helpers.hpp"
#include "qt_bridge.hpp"
#include "gui_state.hpp"
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlPropertyMap>
#include <QQuickItem>
#include <QDir>
#include <QUrl>
#include <filesystem>
#include <QEventLoop>
#include <QMetaObject>
#include <QTimer>
#include <memory>
#include <unordered_map>

namespace radapter::gui
{

struct QMLConfig : WorkerConfig {
    string url;
    optional<Value> properties;
};

RAD_DESCRIBE(QMLConfig) {
    PARENT(WorkerConfig);
    MEMBER("url", &_::url);
    MEMBER("properties", &_::properties);
}

static QMLConfig baseConfig(vector<Value> const& args) {
    QMLConfig c;
    auto first = args.empty() ? Value{} : args[0];
    if (!first.IsString()) {
        Parse(c, first);
        EnsureName(c, c.url);
    }
    return c;
}

static QVariant unwrapQmlVar(QVariant const& var) {
    if (var.metaType().id() >= QMetaType::User) {
        return var.value<QJSValue>().toVariant();
    } else {
        return var;
    }
}

class QMLWorker;

// One QQmlEngine per Instance, shared by all that Instance's QML workers. Each
// worker holds a shared_ptr; the map keeps only a weak_ptr, so the engine is
// destroyed once the last QML worker of the instance goes away.
static std::shared_ptr<QQmlEngine> qmlEngineFor(Instance* inst) {
    static std::unordered_map<Instance*, std::weak_ptr<QQmlEngine>> engines;
    for (auto it = engines.begin(); it != engines.end();) {
        if (it->second.expired()) it = engines.erase(it);
        else ++it;
    }
    auto& slot = engines[inst];
    if (auto engine = slot.lock()) {
        return engine;
    }
    auto engine = std::make_shared<QQmlEngine>();
    slot = engine;
    // QML `Qt.quit()` (e.g. the File→Exit menu) emits these — route them to a
    // cooperative radapter shutdown instead of killing the app out from under us
    QObject::connect(engine.get(), &QQmlEngine::quit, engine.get(),
                     [inst] { inst->Shutdown(); });
    QObject::connect(engine.get(), &QQmlEngine::exit, engine.get(),
                     [inst](int) { inst->Shutdown(); });
    return engine;
}

// A reactive node in the GUI data model, mirroring the radapter message tree:
// each nested map is a child GuiModel reached via branch(). State writes from QML
// go through updateValue() and auto-emit the change; writes from C++ (insert via
// applyIncoming) don't, so inbound data delivered by a pipe doesn't echo back.
// The node also carries the event channel: send() emits a message and received()
// fires on inbound — both scoped to the node's path in the tree.
class GuiModel : public QQmlPropertyMap {
    Q_OBJECT
public:
    GuiModel(QMLWorker* worker, GuiModel* parentNode, QString key, QObject* parent) :
        QQmlPropertyMap(this, parent),
        _worker(worker), _up(parentNode), _key(std::move(key))
    {}

    Q_INVOKABLE radapter::gui::GuiModel* branch(QString const& key) {
        auto* child = childNode(key);
        if (value(key).value<QObject*>() != child) {
            QQmlPropertyMap::insert(key, QVariant::fromValue<QObject*>(child));
        }
        return child;
    }

    Q_INVOKABLE void ensure(QString const& key) {
        if (!contains(key)) QQmlPropertyMap::insert(key, QVariant{});
    }

    Q_INVOKABLE void send(QVariant const& msg);

    void applyIncoming(QVariant const& msg);

signals:
    void received(QVariant const& msg);

protected:
    QVariant updateValue(const QString& key, const QVariant& input) override;

private:
    GuiModel* childNode(QString const& key) {
        if (auto existing = qobject_cast<GuiModel*>(value(key).value<QObject*>())) {
            return existing;
        }
        return new GuiModel(_worker, this, key, this);
    }

    QVariant wrapPath(QVariant payload) const;

    QMLWorker* _worker;
    GuiModel* _up;
    QString _key;
};

class TagsProxy : public QQmlPropertyMap {
    Q_OBJECT
public:
    TagsProxy(radapter::TagRegistry* reg, QQmlPropertyMap* quality, QObject* parent) :
        QQmlPropertyMap(this, parent), _quality(quality), _reg(reg)
    {
        for (auto const& name : reg->TagNames()) {
            if (auto const* tag = reg->GetTag(name)) {
                auto qname = QStringFromUtf8(name);
                QQmlPropertyMap::insert(qname, ToQVariant(tag->value));
                _quality->insert(qname, QString(radapter::TagRegistry::qualityStr(tag->quality)));
            }
        }
        _conn = reg->tagChanged.connect([this](string const& name, Value const& value, string const& q) {
            auto qname = QStringFromUtf8(name);
            auto qvalue = ToQVariant(value);
            auto qquality = QStringFromUtf8(q);
            // queued: re-emit on the next event loop turn, like the old queued signal
            QMetaObject::invokeMethod(this, [this, qname, qvalue, qquality]{
                QQmlPropertyMap::insert(qname, qvalue);
                _quality->insert(qname, qquality);
            }, Qt::QueuedConnection);
        });
    }

    ~TagsProxy() override {
        _reg->tagChanged.disconnect(_conn);
    }

    Q_INVOKABLE void ensure(QString const& name) {
        if (!contains(name)) {
            QQmlPropertyMap::insert(name, QVariant{});
            _quality->insert(name, QStringLiteral("comm_fail"));
        }
    }

private:
    QQmlPropertyMap* _quality;
    radapter::TagRegistry* _reg;
    Signal<void(string const&, Value const&, string const&)>::Connection _conn;
};

class GuiInstanceProxy : public QObject {
    Q_OBJECT
    Q_PROPERTY(radapter::gui::GuiModel* model READ model CONSTANT)
    Q_PROPERTY(QObject* tags READ tags CONSTANT)
    Q_PROPERTY(QObject* quality READ quality CONSTANT)

    QMLWorker* w;
public:
    GuiInstanceProxy(QMLWorker* worker);
    GuiModel* model() const;
    QObject* tags() const;
    QObject* quality() const;
public slots:
    void shutdown(unsigned timeout = 5000);
    void note(QVariant const& data);
};

class QMLWorker final : public radapter::Worker
{
    QMLConfig config;
    std::shared_ptr<QQmlEngine> _engine;
    QQmlComponent* creator = nullptr;
    QObject* root = nullptr;
    GuiModel* model = nullptr;
    GuiInstanceProxy* proxy = nullptr;
    QQmlContext* ctx = nullptr;
    TagsProxy* tags = nullptr;
    QQmlPropertyMap* quality = nullptr;
public:
    QMLWorker(vector<Value> const& args, radapter::Instance* inst) :
		Worker(inst, baseConfig(args), "qml")
    {
        // read on the calling fiber: RunOnLoop below runs on the loop's stack,
        // where the Lua stack of the calling script is out of reach
        auto scriptSource = inst->CurrentScriptSource();
        RunOnLoop(inst, [&, scriptSource = std::move(scriptSource)]{
            _engine = qmlEngineFor(inst);
            auto* engine = _engine.get();
            model = new GuiModel(this, nullptr, QString(), nullptr);
            if (auto* reg = inst->Tags()) {
                quality = new QQmlPropertyMap(nullptr);
                tags = new TagsProxy(reg, quality, nullptr);
            }
            proxy = new GuiInstanceProxy{this};
            ctx = new QQmlContext(engine);
            ctx->setContextProperty("radapter", proxy);
            auto first = args.empty() ? Value{} : args[0];
            if (first.IsString()) {
                creator = new QQmlComponent(engine);
                QUrl base;
                if (IsUrl(scriptSource)) {
                    base = QUrl(QStringFromUtf8(scriptSource));
                } else if (!scriptSource.empty()) {
                    base = QUrl::fromLocalFile(QStringFromUtf8(scriptSource));
                } else if (auto f = inst->CurrentFile()) {
                    base = QUrl::fromLocalFile(QStringFromUtf8(f->u8string()));
                } else {
                    base = QUrl::fromLocalFile(QDir::currentPath() + "/");
                }
                auto code = first.get<string>();
                creator->setData(QByteArray(code.data(), int(code.size())), base);
            } else {
                Parse(config, first);
                // A relative url resolves against the Lua script that asked for it: the
                // script's URL when it was loaded over HTTP, else its file's directory.
                auto resolved = ResolveScriptPath(scriptSource, config.url);
                if (IsUrl(resolved)) {
                    creator = new QQmlComponent(engine, QUrl(QStringFromUtf8(resolved)));
                } else {
                    creator = new QQmlComponent(engine, QStringFromUtf8(resolved));
                }
            }
            if (config.properties) {
                for (auto const& [key, val] : config.properties->Fields()) {
                    ctx->setContextProperty(QStringFromUtf8(key), ToQVariant(val));
                }
            }
            // Remote QML (http/https) loads asynchronously; block until the component resolves
            // before creating it. Local files and inline data are already synchronous.
            if (creator->isLoading()) {
                QEventLoop loop;
                QObject::connect(creator, &QQmlComponent::statusChanged, &loop, &QEventLoop::quit);
                QTimer timeout;
                timeout.setSingleShot(true);
                QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
                timeout.start(30000);
                loop.exec();
                if (creator->isLoading()) {
                    Raise("Timed out loading remote QML: {}", config.url);
                }
            }
            root = creator->create(ctx);
            if (!root) {
                Raise("Could not create qml view: {}", creator->errorString());
            }
            // Item-rooted QML (no QQuickWindow) — register for QML_Tester searches
            if (auto* item = qobject_cast<QQuickItem*>(root))
                GuiState(inst).items.push_back(item);
        });
    }
    ~QMLWorker() override {
        // tear the view (and its bindings) down first, so they don't re-evaluate
        // against a half-destroyed `radapter`/model during teardown
        if (auto* item = qobject_cast<QQuickItem*>(root)) {
            auto& items = GuiState(_Inst).items;
            items.erase(std::remove_if(items.begin(), items.end(),
                [item](auto const& p) { return p.data() == item || !p; }), items.end());
        }
        delete root;
        delete ctx;
        delete tags;
        delete quality;
        delete proxy;
        delete model;
    }
	void OnMsg(Value const& msg) override {
        RunOnLoop(_Inst, [&]{
            model->applyIncoming(ToQVariant(msg));
        });
    }
    GuiModel* dataModel() const { return model; }
    TagsProxy* tagsProxy() const { return tags; }
    QQmlPropertyMap* qualityProxy() const { return quality; }
    void emitModelChange(QVariant const& payload) { SendMsg(FromQVariant(_Inst->_L, payload)); }
};

QVariant GuiModel::wrapPath(QVariant payload) const {
    for (GuiModel const* n = this; n->_up; n = n->_up) {
        QVariantMap wrapped;
        wrapped.insert(n->_key, payload);
        payload = wrapped;
    }
    return payload;
}

QVariant GuiModel::updateValue(const QString& key, const QVariant& input) {
    QVariantMap leaf;
    leaf.insert(key, input);
    _worker->emitModelChange(wrapPath(leaf));
    return input;
}

void GuiModel::send(QVariant const& msg) {
    _worker->emitModelChange(wrapPath(unwrapQmlVar(msg)));
}

void GuiModel::applyIncoming(QVariant const& msg) {
    auto map = msg.toMap();
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        if (it.value().metaType().id() == QMetaType::QVariantMap) {
            // fill the child first, then publish it: a QML binding on this key
            // must not see a half-filled node and latch onto an empty one
            auto* child = childNode(it.key());
            child->applyIncoming(it.value());
            if (value(it.key()).value<QObject*>() != child) {
                QQmlPropertyMap::insert(it.key(), QVariant::fromValue<QObject*>(child));
            }
        } else {
            QQmlPropertyMap::insert(it.key(), it.value());
        }
    }
    emit received(msg);
}

GuiInstanceProxy::GuiInstanceProxy(QMLWorker *worker) : QObject(nullptr), w(worker) {}
GuiModel* GuiInstanceProxy::model() const { return w->dataModel(); }
QObject* GuiInstanceProxy::tags() const { return w->tagsProxy(); }
QObject* GuiInstanceProxy::quality() const { return w->qualityProxy(); }
void GuiInstanceProxy::shutdown(unsigned int timeout) { w->_Inst->Shutdown(timeout); }
void GuiInstanceProxy::note(QVariant const& data) {
    gui::RecordNote(w->_Inst, data);
}

void RegisterQmlWorker(Instance* inst)
{
    inst->RegisterWorker<QMLWorker>("QML");
    inst->RegisterSchema<QMLConfig>("QML");
}

}

#include "gui.moc"
