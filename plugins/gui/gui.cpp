#include <radapter/radapter.hpp>
#include <radapter/logs.hpp>
#include <radapter/function.hpp>
#include <radapter/tags.hpp>
#include <radapter/utils.hpp>
#include "radapter/async_helpers.hpp"
#include "bridge.hpp"
#include "qt_bridge.hpp"
#include "qt_compat.hpp"
#include "gui_state.hpp"
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlPropertyMap>
#include <QQuickItem>
#include <QAbstractListModel>
#include <QDir>
#include <QUrl>
#include <QEventLoop>
#include <QTimer>
#include <QJSValue>
#include <QSet>
#include <algorithm>
#include <memory>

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

class GuiRows : public QAbstractListModel {
public:
    explicit GuiRows(QString keyField, QObject* parent = nullptr) :
        QAbstractListModel(parent), _keyField(std::move(keyField)) {}

    QString keyField() const {
        return _keyField;
    }

    int rowCount(QModelIndex const& parent = {}) const override {
        return parent.isValid() ? 0 : int(_rows.size());
    }

    QVariant data(QModelIndex const& index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= int(_rows.size())) {
            return {};
        }
        auto name = _names.value(role);
        if (name.isEmpty()) {
            return {};
        }
        return _rows[size_t(index.row())].fields.value(name);
    }

    QHash<int, QByteArray> roleNames() const override {
        QHash<int, QByteArray> out;
        for (auto it = _names.constBegin(); it != _names.constEnd(); ++it) {
            out.insert(it.key(), it.value().toUtf8());
        }
        return out;
    }

    void apply(QVariant const& value) {
        auto next = build(value);
        if (_rows.isEmpty() && next.isEmpty()) {
            return;
        }
        if (!next.isEmpty()) {
            adoptRoles(next);
            _rolesOpen = false;
        }
        if (!sameRelativeOrder(next)) {
            reset(next);
            return;
        }
        removeMissing(next);
        insertAdded(next);
        applyFields(next);
    }

private:
    struct Row {
        QString key;
        QVariantMap fields;
    };

    void reset(QVector<Row> const& next) {
        beginResetModel();
        _rows = next;
        endResetModel();
    }

    void removeMissing(QVector<Row> const& next) {
        QSet<QString> const kept = keysOf(next);
        for (int i = int(_rows.size()) - 1; i >= 0; --i) {
            if (kept.contains(_rows[size_t(i)].key)) {
                continue;
            }
            beginRemoveRows({}, i, i);
            _rows.remove(i);
            endRemoveRows();
        }
    }

    void insertAdded(QVector<Row> const& next) {
        for (int i = 0; i < int(next.size()); ++i) {
            if (i < int(_rows.size()) && _rows[size_t(i)].key == next[size_t(i)].key) {
                continue;
            }
            beginInsertRows({}, i, i);
            _rows.insert(i, next[size_t(i)]);
            endInsertRows();
        }
    }

    void applyFields(QVector<Row> const& next) {
        QVector<int> changed;
        int const n = int(std::min(_rows.size(), next.size()));
        for (int i = 0; i < n; ++i) {
            if (_rows[size_t(i)].key != next[size_t(i)].key) {
                continue;
            }
            if (_rows[size_t(i)].fields == next[size_t(i)].fields) {
                continue;
            }
            _rows[size_t(i)].fields = next[size_t(i)].fields;
            changed.push_back(i);
        }
        for (int i = 0; i < changed.size(); ) {
            int first = changed[i];
            int last = first;
            int j = i + 1;
            while (j < changed.size() && changed[j] == last + 1) {
                last = changed[j];
                ++j;
            }
            emit dataChanged(index(first), index(last));
            i = j;
        }
    }

    QVector<Row> build(QVariant const& value) const {
        QVector<Row> rows;
        if (VariantTypeId(value) == QMetaType::QVariantList) {
            auto list = value.toList();
            for (int i = 0; i < list.size(); ++i) {
                bool isMap = VariantTypeId(list[i]) == QMetaType::QVariantMap;
                rows.push_back(makeRow(list[i], isMap ? keyOf(list[i].toMap(), i)
                                                      : "#" + QString::number(i)));
            }
        } else if (VariantTypeId(value) == QMetaType::QVariantMap) {
            auto map = value.toMap();
            for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
                auto row = makeRow(it.value(), it.key());
                if (!row.fields.contains("key")) {
                    row.fields.insert("key", it.key());
                }
                rows.push_back(row);
            }
        }
        QSet<QString> seen;
        int duplicates = 0;
        for (auto const& row: rows) {
            if (seen.contains(row.key)) {
                ++duplicates;
            } else {
                seen.insert(row.key);
            }
        }
        if (duplicates == 0) {
            return rows;
        }
        qWarning("model.rows: %d duplicate key(s), the last one wins", duplicates);
        seen.clear();
        QVector<Row> out;
        for (int i = int(rows.size()) - 1; i >= 0; --i) {
            if (seen.contains(rows[i].key)) {
                continue;
            }
            seen.insert(rows[i].key);
            out.push_back(rows[i]);
        }
        std::reverse(out.begin(), out.end());
        return out;
    }

    Row makeRow(QVariant const& value, QString key) const {
        Row row;
        row.key = std::move(key);
        row.fields = VariantTypeId(value) == QMetaType::QVariantMap
            ? value.toMap() : QVariantMap{{"value", value}};
        return row;
    }

    QString keyOf(QVariantMap const& fields, int index) const {
        if (_keyField.isEmpty()) {
            return QString::number(index);
        }
        auto it = fields.constFind(_keyField);
        if (it == fields.constEnd()) {
            qWarning("model.rows: a row has no '%s' field, using its index",
                     _keyField.toUtf8().constData());
            return "#" + QString::number(index);
        }
        return it.value().toString();
    }

    QSet<QString> keysOf(QVector<Row> const& rows) const {
        QSet<QString> out;
        for (auto const& row: rows) {
            out.insert(row.key);
        }
        return out;
    }

    bool sameRelativeOrder(QVector<Row> const& next) const {
        auto const nextKeys = keysOf(next);
        auto const oldKeys = keysOf(_rows);
        QVector<QString> before, after;
        for (auto const& row: _rows) {
            if (nextKeys.contains(row.key)) {
                before.push_back(row.key);
            }
        }
        for (auto const& row: next) {
            if (oldKeys.contains(row.key)) {
                after.push_back(row.key);
            }
        }
        return before == after;
    }

    // QML asks a model for its roles once, so the roles are fixed by the first
    // push: a field that no row had back then never reaches a delegate
    void adoptRoles(QVector<Row> const& rows) {
        for (auto const& row: rows) {
            for (auto it = row.fields.constBegin(); it != row.fields.constEnd(); ++it) {
                auto const& name = it.key();
                if (_ids.contains(name)) {
                    continue;
                }
                if (!_rolesOpen) {
                    if (!_ignored.contains(name)) {
                        _ignored.insert(name);
                        qWarning("model.rows: '%s' arrived after the roles were fixed, ignoring it",
                                 name.toUtf8().constData());
                    }
                    continue;
                }
                auto id = int(Qt::UserRole) + _names.size() + 1;
                _ids.insert(name, id);
                _names.insert(id, name);
            }
        }
    }

    QString _keyField;
    QVector<Row> _rows;
    QHash<int, QString> _names;
    QHash<QString, int> _ids;
    QSet<QString> _ignored;
    bool _rolesOpen = true;
};

// A reactive node in the GUI data model, mirroring the radapter message tree:
// each nested map is a child GuiModel reached via branch(). State writes from QML
// go through updateValue() and auto-emit the change; writes from C++ (insert via
// applyIncoming) don't, so inbound data delivered by a pipe doesn't echo back.
// The node also carries the event channel: send() emits a message and received()
// fires on inbound — both scoped to the node's path in the tree. Runs on the Qt
// thread; outgoing messages are posted to the worker on the instance loop.
class GuiModel : public QQmlPropertyMap {
    Q_OBJECT
public:
    GuiModel(SessionPtr session, WorkerHandle worker, GuiModel* parentNode, QString key, QObject* parent) :
        QQmlPropertyMap(this, parent),
        _session(std::move(session)), _worker(std::move(worker)), _up(parentNode), _key(std::move(key))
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

    Q_INVOKABLE QAbstractListModel* rows(QString const& field) {
        return rowsOf(field, QString{});
    }

    Q_INVOKABLE QAbstractListModel* rows(QString const& field, QVariant const& keyField) {
        return rowsOf(field, keyField.toString());
    }

    Q_INVOKABLE void defaults(QJSValue const& values);

    Q_INVOKABLE void send(QJSValue const& msg);

    void applyIncoming(QVariant const& msg);

    void emitEvent(QVariant const& payload) {
        emit event(payload);
    }

    void reset(QVariant const& state) {
        clearState();
        applyDefaults();
        if (state.isValid()) {
            applyIncoming(state);
        }
    }

signals:
    void received(QVariant const& msg);
    void event(QVariant const& payload);

protected:
    QVariant updateValue(const QString& key, const QVariant& input) override;

private:
    QAbstractListModel* rowsOf(QString const& field, QString const& keyField) {
        if (auto* model = _rows.value(field)) {
            if (model->keyField() != keyField) {
                qWarning("model.rows: '%s' already has keyField '%s', ignoring '%s'",
                         field.toUtf8().constData(), model->keyField().toUtf8().constData(),
                         keyField.toUtf8().constData());
            }
            return model;
        }
        auto* model = new GuiRows(keyField, this);
        _rows.insert(field, model);
        if (auto* child = qobject_cast<GuiModel*>(value(field).value<QObject*>())) {
            auto state = child->stateMap();
            QQmlPropertyMap::insert(field, state);
            model->apply(state);
        } else if (contains(field)) {
            model->apply(value(field));
        }
        return model;
    }

    QVariantMap stateMap() {
        QVariantMap out;
        for (auto const& key: keys()) {
            if (auto* child = qobject_cast<GuiModel*>(value(key).value<QObject*>())) {
                out.insert(key, child->stateMap());
            } else if (hasValue(key)) {
                out.insert(key, value(key));
            }
        }
        return out;
    }

    void recordDefaults(QVariantMap const& values) {
        for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
            _defaults.insert(it.key(), it.value());
            if (_rows.contains(it.key())) {
                continue;
            }
            if (VariantTypeId(it.value()) == QMetaType::QVariantMap && isNamespace(it.key())) {
                branch(it.key())->recordDefaults(it.value().toMap());
            }
        }
    }

    void applyDefaults() {
        for (auto it = _defaults.constBegin(); it != _defaults.constEnd(); ++it) {
            if (auto* model = _rows.value(it.key())) {
                if (!hasValue(it.key())) {
                    QQmlPropertyMap::insert(it.key(), it.value());
                    model->apply(it.value());
                }
            } else if (VariantTypeId(it.value()) == QMetaType::QVariantMap) {
                if (isNamespace(it.key())) {
                    auto* child = branch(it.key());
                    child->recordDefaults(it.value().toMap());
                    child->applyDefaults();
                }
            } else if (!hasValue(it.key())) {
                QQmlPropertyMap::insert(it.key(), it.value());
            }
        }
    }

    void clearState() {
        for (auto* model: _rows) {
            model->apply(QVariant{});
        }
        for (auto const& key: keys()) {
            if (auto* child = qobject_cast<GuiModel*>(value(key).value<QObject*>())) {
                child->reset(QVariant{});
            } else {
                QQmlPropertyMap::clear(key);
            }
        }
    }

    // a QML read of an unknown key already created it, holding an invalid value
    bool hasValue(QString const& key) const {
        return contains(key) && value(key).isValid();
    }

    bool isNamespace(QString const& key) const {
        return !hasValue(key) || qobject_cast<GuiModel*>(value(key).value<QObject*>()) != nullptr;
    }

    GuiModel* childNode(QString const& key) {
        if (auto existing = qobject_cast<GuiModel*>(value(key).value<QObject*>())) {
            return existing;
        }
        return new GuiModel(_session, _worker, this, key, this);
    }

    QVariant wrapPath(QVariant payload) const;
    void emitModelChange(QVariant payload);

    QVariantMap _defaults;
    QHash<QString, GuiRows*> _rows;
    SessionPtr _session;
    WorkerHandle _worker;
    GuiModel* _up;
    QString _key;
};

class TagsProxy : public QQmlPropertyMap {
    Q_OBJECT
public:
    TagsProxy(QVariantMap const& values, QVariantMap const& qualityValues,
              QQmlPropertyMap* quality, QObject* parent) :
        QQmlPropertyMap(this, parent), _quality(quality)
    {
        for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
            QQmlPropertyMap::insert(it.key(), it.value());
        }
        for (auto it = qualityValues.constBegin(); it != qualityValues.constEnd(); ++it) {
            _quality->insert(it.key(), it.value());
        }
    }

    Q_INVOKABLE void ensure(QString const& name) {
        if (!contains(name)) {
            QQmlPropertyMap::insert(name, QVariant{});
            _quality->insert(name, QStringLiteral("comm_fail"));
        }
    }

    void Apply(QString const& name, QVariant const& value, QString const& quality) {
        QQmlPropertyMap::insert(name, value);
        _quality->insert(name, quality);
    }

private:
    QQmlPropertyMap* _quality;
};

class GuiInstanceProxy : public QObject {
    Q_OBJECT
    Q_PROPERTY(radapter::gui::GuiModel* model READ model CONSTANT)
    Q_PROPERTY(QObject* tags READ tags CONSTANT)
    Q_PROPERTY(QObject* quality READ quality CONSTANT)

    UiSession* _ui;
    SessionPtr _session;
    GuiModel* _model;
    QObject* _tags;
    QObject* _quality;
public:
    GuiInstanceProxy(UiSession* ui, SessionPtr session, GuiModel* model, QObject* tags, QObject* quality) :
        QObject(nullptr), _ui(ui), _session(std::move(session)), _model(model), _tags(tags), _quality(quality)
    {}
    GuiModel* model() const { return _model; }
    QObject* tags() const { return _tags; }
    QObject* quality() const { return _quality; }
public slots:
    void shutdown(unsigned timeout = 5000) {
        auto s = _session;
        s->Post([s, timeout]{
            if (auto* inst = s->Inst()) inst->Shutdown(timeout);
        });
    }
    void note(QJSValue const& data) {
        if (_ui) _ui->RecordNote(PlainVariant(data, _ui));
    }
};

struct ViewInit {
    SessionPtr session;
    uint64_t viewId = 0;
    WorkerHandle worker;
    bool inlineSource = false;
    QString code;
    QUrl baseUrl;
    QUrl url;
    QString path;
    bool hasTags = false;
    QVariantMap properties;
    TagSnapshot tags;
};

static void CreateQmlView(ViewInit init) {
    auto& ui = UiFor(init.session);
    auto* engine = ui.Engine();
    auto view = std::make_unique<QmlView>();
    view->id = init.viewId;
    view->model = new GuiModel(init.session, init.worker, nullptr, QString(), nullptr);
    if (init.hasTags) {
        view->quality = new QQmlPropertyMap(nullptr);
        view->tags = new TagsProxy(init.tags.values, init.tags.quality, view->quality, nullptr);
    }
    view->proxy = new GuiInstanceProxy(&ui, init.session, view->model, view->tags, view->quality);
    view->ctx = new QQmlContext(engine);
    view->ctx->setContextProperty("radapter", view->proxy);
    if (init.inlineSource) {
        view->creator = new QQmlComponent(engine, engine);
        auto code = init.code.toUtf8();
        view->creator->setData(code, init.baseUrl);
    } else if (init.url.isValid()) {
        view->creator = new QQmlComponent(engine, init.url, engine);
    } else {
        view->creator = new QQmlComponent(engine, init.path, engine);
    }
    for (auto it = init.properties.constBegin(); it != init.properties.constEnd(); ++it) {
        view->ctx->setContextProperty(it.key(), MaterializeForQml(it.value(), ui));
    }
    // Remote QML (http/https) loads asynchronously; block the Qt thread until the
    // component resolves before creating it. Local files and inline data are
    // already synchronous.
    if (view->creator->status() == QQmlComponent::Loading) {
        QEventLoop loop;
        QObject::connect(view->creator, &QQmlComponent::statusChanged, &loop, &QEventLoop::quit);
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(30000);
        loop.exec();
        if (view->creator->status() == QQmlComponent::Loading) {
            Raise("Timed out loading remote QML: {}",
                  init.url.isValid() ? init.url.toString() : init.path);
        }
    }
    auto* root = view->creator->create(view->ctx);
    if (!root) {
        Raise("Could not create qml view: {}", view->creator->errorString());
    }
    view->root = root;
    if (auto* item = qobject_cast<QQuickItem*>(root)) {
        ui.items.push_back(item);
    }
    ui.views.emplace(init.viewId, std::move(view));
}

QmlView::~QmlView() {
    delete root;
    delete ctx;
    delete tags;
    delete quality;
    delete proxy;
    delete model;
}

void ApplyViewTag(SessionPtr const& session, uint64_t viewId, QString const& name,
                  QVariant const& value, QString const& quality) {
    if (auto* ui = FindUi(session->Id())) {
        if (auto* v = ui->View(viewId); v && v->tags) {
            v->tags->Apply(name, MaterializeForQml(value, *ui), quality);
        }
    }
}

static TagSnapshot SnapshotTags(Instance* inst) {
    TagSnapshot out;
    auto* reg = inst->Tags();
    if (!reg) {
        return out;
    }
    for (auto const& name : reg->TagNames()) {
        if (auto const* tag = reg->GetTag(name)) {
            auto qname = QStringFromUtf8(name);
            out.values.insert(qname, ToQVariant(tag->value));
            out.quality.insert(qname,
                QString::fromUtf8(radapter::TagRegistry::qualityStr(tag->quality)));
        }
    }
    return out;
}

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
    leaf.insert(key, PlainVariant(input, FindUi(_session->Id())));
    emitModelChange(wrapPath(leaf));
    return input;
}

void GuiModel::send(QJSValue const& msg) {
    emitModelChange(wrapPath(PlainVariant(msg, FindUi(_session->Id()))));
}

void GuiModel::emitModelChange(QVariant payload) {
    auto s = _session;
    s->Post([s, w = _worker, payload = std::move(payload)]() mutable {
        if (auto* worker = w.get()) {
            worker->SendMsg(FromQVariant(worker->_Inst->LuaState(), payload));
        }
    });
}

void GuiModel::defaults(QJSValue const& values) {
    if (!values.isObject()) {
        Raise("defaults: object expected");
    }
    recordDefaults(PlainVariant(values, FindUi(_session->Id())).toMap());
    applyDefaults();
}

void GuiModel::applyIncoming(QVariant const& msg) {
    auto map = msg.toMap();
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        if (auto* model = _rows.value(it.key())) {
            auto* ui = FindUi(_session->Id());
            auto v = ui ? MaterializeForQml(it.value(), *ui) : it.value();
            QQmlPropertyMap::insert(it.key(), v);
            model->apply(v);
            continue;
        }
        if (VariantTypeId(it.value()) == QMetaType::QVariantMap) {
            // fill the child first, then publish it: a QML binding on this key
            // must not see a half-filled node and latch onto an empty one
            auto* child = childNode(it.key());
            child->applyIncoming(it.value());
            if (value(it.key()).value<QObject*>() != child) {
                QQmlPropertyMap::insert(it.key(), QVariant::fromValue<QObject*>(child));
            }
        } else {
            auto* ui = FindUi(_session->Id());
            auto v = ui ? MaterializeForQml(it.value(), *ui) : it.value();
            QQmlPropertyMap::insert(it.key(), v);
        }
    }
    emit received(msg);
}

class QMLWorker final : public radapter::Worker
{
    QMLConfig config;
    SessionPtr _session;
    uint64_t _viewId = 0;
    Signal<void(string const&, Value const&, string const&)>::Connection _tagConn;
public:
    QMLWorker(vector<Value> const& args, radapter::Instance* inst) :
        Worker(inst, baseConfig(args), "qml")
    {
        _session = GetSession(inst);
        _viewId = _session->NextId();
        auto scriptSource = inst->CurrentScriptSource();

        ViewInit init;
        init.session = _session;
        init.viewId = _viewId;
        init.worker = Handle();
        auto first = args.empty() ? Value{} : args[0];
        if (first.IsString()) {
            init.inlineSource = true;
            auto code = first.get<string>();
            init.code = QStringFromUtf8(code);
            if (IsUrl(scriptSource)) {
                init.baseUrl = QUrl(QStringFromUtf8(scriptSource));
            } else if (!scriptSource.empty()) {
                init.baseUrl = QUrl::fromLocalFile(QStringFromUtf8(scriptSource));
            } else if (auto f = inst->CurrentFile()) {
                init.baseUrl = QUrl::fromLocalFile(QStringFromUtf8(f->u8string()));
            } else {
                init.baseUrl = QUrl::fromLocalFile(QDir::currentPath() + "/");
            }
        } else {
            Parse(config, first);
            // A relative url resolves against the Lua script that asked for it: the
            // script's URL when it was loaded over HTTP, else its file's directory.
            auto resolved = ResolveScriptPath(scriptSource, config.url);
            if (IsUrl(resolved)) {
                init.url = QUrl(QStringFromUtf8(resolved));
            } else {
                init.path = QStringFromUtf8(resolved);
            }
        }
        if (config.properties) {
            init.properties = ToQVariant(*config.properties).toMap();
        }
        if (auto* reg = inst->Tags()) {
            init.hasTags = true;
            init.tags = SnapshotTags(inst);
            _tagConn = reg->tagChanged.connect(
                [session = _session, viewId = _viewId](string const& name, Value const& value, string const& q) {
                    auto qname = QStringFromUtf8(name);
                    auto qvalue = ToQVariant(value);
                    auto qquality = QStringFromUtf8(q);
                    PostQt([session, viewId, qname, qvalue, qquality]{
                        ApplyViewTag(session, viewId, qname, qvalue, qquality);
                    });
                });
        }
        CallQtSync(_session, [init = std::move(init)]() mutable {
            CreateQmlView(std::move(init));
        });
    }

    ~QMLWorker() override {
        if (_tagConn) {
            if (auto* reg = _Inst->Tags()) {
                reg->tagChanged.disconnect(_tagConn);
            }
            _tagConn = {};
        }
        auto session = _session;
        auto viewId = _viewId;
        PostQt([session, viewId]{
            DestroyView(session, viewId);
        });
    }

    void OnMsg(Value const& msg) override {
        auto q = ToQVariant(msg);
        auto session = _session;
        auto viewId = _viewId;
        PostQt([session, viewId, q = std::move(q)]() mutable {
            if (auto* ui = FindUi(session->Id())) {
                if (auto* v = ui->View(viewId)) {
                    v->model->applyIncoming(q);
                }
            }
        });
    }

    Value Event(vector<Value> const& args) {
        if (args.empty()) {
            Raise("event: payload expected");
        }
        auto q = ToQVariant(args[0]);
        auto session = _session;
        auto viewId = _viewId;
        PostQt([session, viewId, q = std::move(q)]() mutable {
            if (auto* ui = FindUi(session->Id())) {
                if (auto* v = ui->View(viewId)) {
                    v->model->emitEvent(MaterializeForQml(q, *ui));
                }
            }
        });
        return {};
    }

    Value Reset(vector<Value> const& args) {
        QVariant q;
        if (!args.empty()) {
            q = ToQVariant(args[0]);
        }
        auto session = _session;
        auto viewId = _viewId;
        PostQt([session, viewId, q = std::move(q)]() mutable {
            if (auto* ui = FindUi(session->Id())) {
                if (auto* v = ui->View(viewId)) {
                    v->model->reset(q);
                }
            }
        });
        return {};
    }
};

void RegisterQmlWorker(Instance* inst)
{
    inst->RegisterWorker<QMLWorker>("QML", {
        {"event", AsExtraMethod<&QMLWorker::Event>},
        {"reset", AsExtraMethod<&QMLWorker::Reset>},
    });
    inst->RegisterSchema<QMLConfig>("QML");
}

}

#include "gui.moc"
