#include <QGuiApplication>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QElapsedTimer>
#include <QThread>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <QPointer>
#include <algorithm>
#include <optional>

#include "radapter/async_helpers.hpp"
#include "radapter/radapter.hpp"
#include "bridge.hpp"
#include "qt_bridge.hpp"
#include "qt_compat.hpp"
#include "gui_state.hpp"

namespace radapter {
namespace qml_test {

using gui::GetSession;
using gui::PlainVariant;
using gui::SessionPtr;
using gui::TesterState;
using gui::UiFor;
using gui::UiSession;

// ---------------------------------------------------------------------------
// Key / modifier / button name tables (all lowercase — lookup lowercases input)
// ---------------------------------------------------------------------------

static QHash<QString, int> makeKeyMap() {
    QHash<QString, int> m;
    for (int i = 0; i < 26; i++)
        m[QChar('a' + i)] = Qt::Key_A + i;
    for (int i = 0; i < 10; i++)
        m[QChar('0' + i)] = Qt::Key_0 + i;
    for (int i = 1; i <= 35; i++)
        m[QString("f%1").arg(i)] = Qt::Key_F1 + i - 1;
    m["return"]    = Qt::Key_Return;
    m["enter"]     = Qt::Key_Enter;
    m["tab"]       = Qt::Key_Tab;
    m["backspace"] = Qt::Key_Backspace;
    m["space"]     = Qt::Key_Space;
    m["escape"]    = Qt::Key_Escape;
    m["esc"]       = Qt::Key_Escape;
    m["delete"]    = Qt::Key_Delete;
    m["del"]       = Qt::Key_Delete;
    m["insert"]    = Qt::Key_Insert;
    m["ins"]       = Qt::Key_Insert;
    m["home"]      = Qt::Key_Home;
    m["end"]       = Qt::Key_End;
    m["pageup"]    = Qt::Key_PageUp;
    m["pgup"]      = Qt::Key_PageUp;
    m["pagedown"]  = Qt::Key_PageDown;
    m["pgdown"]    = Qt::Key_PageDown;
    m["left"]      = Qt::Key_Left;
    m["right"]     = Qt::Key_Right;
    m["up"]        = Qt::Key_Up;
    m["down"]      = Qt::Key_Down;
    m["shift"]     = Qt::Key_Shift;
    m["control"]   = Qt::Key_Control;
    m["ctrl"]      = Qt::Key_Control;
    m["alt"]       = Qt::Key_Alt;
    m["meta"]      = Qt::Key_Meta;
    m["capslock"]  = Qt::Key_CapsLock;
    m["numlock"]   = Qt::Key_NumLock;
    m["print"]     = Qt::Key_Print;
    m["pause"]     = Qt::Key_Pause;
    m["menu"]      = Qt::Key_Menu;
    return m;
}

static const QHash<QString, int> keyMap = makeKeyMap();

static int parseKey(QVariant const& arg) {
    if (gui::VariantTypeId(arg) == QMetaType::Int || gui::VariantTypeId(arg) == QMetaType::LongLong)
        return arg.toInt();
    auto it = keyMap.find(arg.toString().toLower());
    if (it != keyMap.end()) return *it;
    Raise("QML_Tester: unknown key name '{}'", arg.toString());
}

static QHash<QString, Qt::KeyboardModifier> makeModMap() {
    QHash<QString, Qt::KeyboardModifier> m;
    m["shift"]   = Qt::ShiftModifier;
    m["ctrl"]    = Qt::ControlModifier;
    m["control"] = Qt::ControlModifier;
    m["alt"]     = Qt::AltModifier;
    m["meta"]    = Qt::MetaModifier;
    return m;
}

static const QHash<QString, Qt::KeyboardModifier> modMap = makeModMap();

static Qt::KeyboardModifiers parseMods(QVariantList const& args, int startIdx) {
    Qt::KeyboardModifiers mods = Qt::NoModifier;
    for (int i = startIdx; i < args.size(); i++) {
        if (gui::VariantTypeId(args[i]) != QMetaType::QString) continue;
        auto it = modMap.find(args[i].toString().toLower());
        if (it != modMap.end())
            mods |= *it;
    }
    return mods;
}

static Qt::MouseButton btnFromStr(QString const& s) {
    if (s == "right")  return Qt::RightButton;
    if (s == "middle") return Qt::MiddleButton;
    return Qt::LeftButton;
}

// ---------------------------------------------------------------------------
// Shared helpers (Qt thread only)
// ---------------------------------------------------------------------------

static std::vector<QQuickWindow*> guiWindows() {
    std::vector<QQuickWindow*> out;
    for (auto* w : QGuiApplication::topLevelWindows())
        if (auto* qw = qobject_cast<QQuickWindow*>(w))
            out.push_back(qw);
    return out;
}

static void processEvents() {
    QCoreApplication::processEvents(QEventLoop::AllEvents);
}

static void busyWaitMs(int ms) {
    QElapsedTimer t; t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        auto remaining = ms - int(t.elapsed());
        if (remaining > 0)
            QThread::msleep(static_cast<unsigned long>(std::min(5, remaining)));
    }
}

static bool grabWindowTo(QQuickWindow* win, QString const& path) {
    QCoreApplication::processEvents(QEventLoop::AllEvents);
    auto img = win->grabWindow();
    if (img.isNull()) return false;
    img.save(path);
    return true;
}

static void sendWheelEvent(QQuickWindow* win, QPointF const& localPos, QPointF const& globalPos,
                           QPoint const& angleDelta) {
    QWheelEvent e(localPos, globalPos, QPoint(), angleDelta,
                  Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(win, &e);
}

static QVariantList parseEventsArray(QByteArray const& json, QString const& what) {
    QJsonParseError err;
    auto doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        Raise("{}: not a JSON array", what);
    return doc.array().toVariantList();
}

// Feed a recorded event array back through QCoreApplication::sendEvent on `win`,
// honouring the inter-event delays (divided by `speed`).
static void replayEventsOn(QQuickWindow* win, QVariantList const& events, double speed) {
    auto toGlobal = [win](qreal x, qreal y) {
        return win->mapToGlobal(QPoint(qRound(x), qRound(y)));
    };
    qint64 prevT = 0;
    Qt::MouseButtons heldButtons = Qt::NoButton;
    for (auto const& val : events) {
        auto obj = val.toMap();
        qint64 t = obj["t"].toLongLong();
        qint64 delay = qMax(qint64(0), t - prevT);
        prevT = t;
        if (delay > 0)
            busyWaitMs(qRound(double(delay) / speed));

        QString type = obj["type"].toString();
        if (type == "mousePress" || type == "mouseRelease" || type == "mouseMove") {
            auto x = obj["x"].toDouble(), y = obj["y"].toDouble();
            auto gp = toGlobal(x, y);
            if (type == "mouseMove") {
                QMouseEvent e(QEvent::MouseMove, QPointF(x, y), gp, Qt::NoButton, heldButtons, Qt::NoModifier);
                QCoreApplication::sendEvent(win, &e);
            } else {
                auto btn = btnFromStr(obj["btn"].toString());
                auto eType = type == "mousePress" ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease;
                bool isPress = (eType == QEvent::MouseButtonPress);
                if (isPress) heldButtons |=  btn;
                else         heldButtons &= ~btn;
                QMouseEvent e(eType, QPointF(x, y), gp, btn, heldButtons, Qt::NoModifier);
                QCoreApplication::sendEvent(win, &e);
            }
        } else if (type == "keyPress" || type == "keyRelease") {
            int key = obj["key"].toInt(), mods = obj["mods"].toInt();
            QString text = obj["text"].toString();
            auto eType = type == "keyPress" ? QEvent::KeyPress : QEvent::KeyRelease;
            QKeyEvent e(eType, key, Qt::KeyboardModifiers(mods), text);
            QCoreApplication::sendEvent(win, &e);
        } else if (type == "wheel") {
            auto x = obj["x"].toDouble(), y = obj["y"].toDouble();
            int delta = obj["delta"].toInt();
            sendWheelEvent(win, QPointF(x, y), toGlobal(x, y), QPoint(0, delta));
        } else if (type == "screenshot") {
            auto spath = obj["path"].toString();
            if (!spath.isEmpty()) grabWindowTo(win, spath);
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents);
    }
}

static QQuickWindow* checkWindow(gui::UiSession& ui, gui::TesterState& ts, const char* op = "this operation") {
    if (!ts.curWindow) {
        auto wins = guiWindows();
        if (!wins.empty())
            ts.curWindow = wins.front();
    }
    if (!ts.curWindow) {
        bool hasItems = false;
        for (auto& p : ui.items)
            if (p) { hasItems = true; break; }
        if (hasItems)
            Raise("QML_Tester: {} requires a QQuickWindow root, but the loaded QML has an Item root — wrap it in Window{{}} or ApplicationWindow{{}} to enable this", op);
        Raise("QML_Tester: no QML window — open one with QML{{...}} first");
    }
    return ts.curWindow.data();
}

static QPoint toGlobal(QQuickWindow* win, qreal x, qreal y) {
    return win->mapToGlobal(QPoint(int(x), int(y)));
}

static QQuickItem* findRecursive(QQuickItem* parent, QString const& name) {
    if (!parent) return nullptr;
    if (parent->objectName() == name) return parent;
    for (auto* child : parent->childItems()) {
        if (auto* found = findRecursive(child, name))
            return found;
    }
    return nullptr;
}

static void findAllRecursive(QQuickItem* parent, QString const& name, std::vector<QQuickItem*>& out) {
    if (!parent) return;
    if (parent->objectName() == name) out.push_back(parent);
    for (auto* child : parent->childItems())
        findAllRecursive(child, name, out);
}

static QQuickItem* findItem(gui::UiSession& ui, gui::TesterState& ts, QString const& name) {
    // search all QQuickWindow content trees first, updating curWindow on match
    for (auto* win : guiWindows()) {
        if (auto* found = findRecursive(win->contentItem(), name)) {
            ts.curWindow = win;
            ts.curItem = found;
            return found;
        }
    }
    // fall back to non-window Item roots (Item-rooted QML files)
    for (auto& p : ui.items) {
        if (!p) continue;
        if (auto* found = findRecursive(p.data(), name)) {
            ts.curItem = found;
            return found;
        }
    }
    return nullptr;
}

static std::vector<QQuickItem*> findItems(gui::UiSession& ui, QString const& name) {
    std::vector<QQuickItem*> out;
    for (auto* win : guiWindows())
        findAllRecursive(win->contentItem(), name, out);
    for (auto& p : ui.items)
        if (p) findAllRecursive(p.data(), name, out);
    return out;
}

static QVariant itemProperty(gui::TesterState& ts, QString const& name) {
    if (!ts.curItem)
        Raise("QML_Tester: no current item — call :find() first");
    return ts.curItem->property(name.toUtf8().constData());
}

static QVariant itemProperty(gui::UiSession& ui, gui::TesterState& ts, QString const& itemName, QString const& propName) {
    if (!findItem(ui, ts, itemName))
        Raise("QML_Tester.prop: item '{}' not found", itemName);
    return itemProperty(ts, propName);
}

static void setItemProperty(gui::TesterState& ts, QString const& name, QVariant const& value) {
    if (!ts.curItem)
        Raise("QML_Tester: no current item — call :find() first");
    ts.curItem->setProperty(name.toUtf8().constData(), value);
}

static void setItemProperty(gui::UiSession& ui, gui::TesterState& ts, QString const& itemName, QString const& propName, QVariant const& value) {
    if (!findItem(ui, ts, itemName))
        Raise("QML_Tester.set_prop: item '{}' not found", itemName);
    setItemProperty(ts, propName, value);
}

static QPointF itemCenter(gui::TesterState& ts) {
    if (!ts.curItem)
        Raise("QML_Tester: no current item — call :find() first");
    return ts.curItem->mapToScene(QPointF(ts.curItem->width() / 2, ts.curItem->height() / 2));
}

static QPointF itemCenter(gui::UiSession& ui, gui::TesterState& ts, QString const& itemName) {
    if (!findItem(ui, ts, itemName))
        Raise("QML_Tester.center: item '{}' not found", itemName);
    return itemCenter(ts);
}

static void mouseClick(gui::UiSession& ui, gui::TesterState& ts, qreal x, qreal y, QString const& btn) {
    QPointer<QQuickWindow> win = checkWindow(ui, ts);
    auto button = btnFromStr(btn);
    auto gp = toGlobal(win, x, y);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(x, y), gp, button, button, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &press);
    processEvents();
    if (!win) return;
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(x, y), gp, button, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &release);
    processEvents();
}

static void mouseDblClick(gui::UiSession& ui, gui::TesterState& ts, qreal x, qreal y, QString const& btn) {
    QPointer<QQuickWindow> win = checkWindow(ui, ts);
    auto button = btnFromStr(btn);
    auto gp = toGlobal(win, x, y);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(x, y), gp, button, button, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &press);
    processEvents();
    if (!win) return;
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(x, y), gp, button, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &release);
    processEvents();
    if (!win) return;
    QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(x, y), gp, button, button, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &dbl);
    processEvents();
    if (!win) return;
    QMouseEvent release2(QEvent::MouseButtonRelease, QPointF(x, y), gp, button, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &release2);
    processEvents();
}

static void mousePress(gui::UiSession& ui, gui::TesterState& ts, qreal x, qreal y, QString const& btn) {
    auto* win = checkWindow(ui, ts);
    auto button = btnFromStr(btn);
    ts.buttons |= button;
    QMouseEvent e(QEvent::MouseButtonPress, QPointF(x, y), toGlobal(win, x, y), button, ts.buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &e);
    processEvents();
}

static void mouseRelease(gui::UiSession& ui, gui::TesterState& ts, qreal x, qreal y, QString const& btn) {
    auto* win = checkWindow(ui, ts);
    auto button = btnFromStr(btn);
    ts.buttons &= ~button;
    QMouseEvent e(QEvent::MouseButtonRelease, QPointF(x, y), toGlobal(win, x, y), button, ts.buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &e);
    processEvents();
}

static void mouseMove(gui::UiSession& ui, gui::TesterState& ts, qreal x, qreal y) {
    auto* win = checkWindow(ui, ts);
    auto gp = toGlobal(win, x, y);
    QMouseEvent e(QEvent::MouseMove, QPointF(x, y), gp, Qt::NoButton, ts.buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(win, &e);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Qt5 delivers MouseArea hover state through hover events, not mouse moves
    if (ts.buttons == Qt::NoButton) {
        QHoverEvent hover(QEvent::HoverMove, QPointF(x, y), ts.hoverPos, Qt::NoModifier);
        ts.hoverPos = QPointF(x, y);
        QCoreApplication::sendEvent(win, &hover);
    }
#endif
}

static void mouseWheel(gui::UiSession& ui, gui::TesterState& ts, qreal x, qreal y, int delta) {
    auto* win = checkWindow(ui, ts);
    auto gp = toGlobal(win, x, y);
    sendWheelEvent(win, QPointF(x, y), gp, QPoint(0, delta));
    processEvents();
}

static void pressKey(gui::UiSession& ui, gui::TesterState& ts, int key, Qt::KeyboardModifiers mods, QString const& text) {
    auto* win = checkWindow(ui, ts);
    QKeyEvent e(QEvent::KeyPress, key, mods, text);
    QCoreApplication::sendEvent(win, &e);
}

static void releaseKey(gui::UiSession& ui, gui::TesterState& ts, int key, Qt::KeyboardModifiers mods, QString const& text) {
    auto* win = checkWindow(ui, ts);
    QKeyEvent e(QEvent::KeyRelease, key, mods, text);
    QCoreApplication::sendEvent(win, &e);
}

static void clickKey(gui::UiSession& ui, gui::TesterState& ts, int key, Qt::KeyboardModifiers mods, QString const& text) {
    pressKey(ui, ts, key, mods, text);
    releaseKey(ui, ts, key, mods, text);
    processEvents();
}

// ---------------------------------------------------------------------------
// QML_Tester — a Worker exposing the test actions to Lua. Every action runs as
// a task on the Qt thread; the awaiting Lua fiber resumes with the result.
// ---------------------------------------------------------------------------

class QML_Tester : public Worker {
public:
    SessionPtr _session;
    uint64_t _testerId = 0;

    QML_Tester(WorkerArguments, Instance* inst) : Worker(inst, "qml_test") {
        _session = GetSession(inst);
        _testerId = _session->NextId();
    }

    void OnMsg(Value const&) override {}

    template<typename Fn>
    auto RunQt(Fn&& fn) const {
        auto session = _session;
        auto id = _testerId;
        return CallQtSync(session, [session, id, fn = std::forward<Fn>(fn)]() mutable {
            auto& ui = UiFor(session);
            auto& ts = ui.Tester(id);
            return fn(ui, ts);
        });
    }

    void runWait(int ms) {
        RunQt([ms](UiSession&, TesterState&) {
            busyWaitMs(ms);
        });
    }

    void processEvents() {
        RunQt([](UiSession&, TesterState&) {
            qml_test::processEvents();
        });
    }

    void mouseClick(qreal x, qreal y, QString const& btn = QStringLiteral("left")) {
        RunQt([x, y, btn](UiSession& ui, TesterState& ts) { qml_test::mouseClick(ui, ts, x, y, btn); });
    }

    void mouseDblClick(qreal x, qreal y, QString const& btn = QStringLiteral("left")) {
        RunQt([x, y, btn](UiSession& ui, TesterState& ts) { qml_test::mouseDblClick(ui, ts, x, y, btn); });
    }

    void mousePress(qreal x, qreal y, QString const& btn) {
        RunQt([x, y, btn](UiSession& ui, TesterState& ts) { qml_test::mousePress(ui, ts, x, y, btn); });
    }

    void mouseRelease(qreal x, qreal y, QString const& btn) {
        RunQt([x, y, btn](UiSession& ui, TesterState& ts) { qml_test::mouseRelease(ui, ts, x, y, btn); });
    }

    void mouseMove(qreal x, qreal y) {
        RunQt([x, y](UiSession& ui, TesterState& ts) { qml_test::mouseMove(ui, ts, x, y); });
    }

    void mouseWheel(qreal x, qreal y, int delta) {
        RunQt([x, y, delta](UiSession& ui, TesterState& ts) { qml_test::mouseWheel(ui, ts, x, y, delta); });
    }

    void clickItem(QString const& itemName) {
        RunQt([itemName](UiSession& ui, TesterState& ts) {
            if (!findItem(ui, ts, itemName))
                Raise("QML_Tester.click_item: item '{}' not found", itemName);
            auto c = itemCenter(ts);
            qml_test::mouseClick(ui, ts, c.x(), c.y(), QStringLiteral("left"));
        });
    }

    void pressKey(int key, Qt::KeyboardModifiers mods, QString const& text) {
        RunQt([key, mods, text](UiSession& ui, TesterState& ts) {
            qml_test::pressKey(ui, ts, key, mods, text);
        });
    }

    void releaseKey(int key, Qt::KeyboardModifiers mods, QString const& text) {
        RunQt([key, mods, text](UiSession& ui, TesterState& ts) {
            qml_test::releaseKey(ui, ts, key, mods, text);
        });
    }

    void clickKey(int key, Qt::KeyboardModifiers mods, QString const& text = QString{}) {
        RunQt([key, mods, text](UiSession& ui, TesterState& ts) {
            qml_test::clickKey(ui, ts, key, mods, text);
        });
    }

    void typeText(QString const& text) {
        RunQt([text](UiSession& ui, TesterState& ts) {
            for (auto const& ch : text) {
                int key = 0;
                QString txt(ch);
                if (ch == '\n' || ch == '\r')      { key = Qt::Key_Return;    txt.clear(); }
                else if (ch == '\t')                { key = Qt::Key_Tab;       txt.clear(); }
                else if (ch == '\b')                { key = Qt::Key_Backspace; txt.clear(); }
                else                                  key = ch.unicode();
                qml_test::clickKey(ui, ts, key, Qt::NoModifier, txt);
                busyWaitMs(5);
            }
        });
    }

    bool doScreenshot(QString const& path) {
        return RunQt([path](UiSession& ui, TesterState& ts) {
            return grabWindowTo(checkWindow(ui, ts), path);
        });
    }

    void collectGarbage() {
        RunQt([](UiSession& ui, TesterState&) {
            if (auto* eng = ui.Engine()) {
                eng->collectGarbage();
            }
        });
    }

    void startRecording() {
        RunQt([](UiSession& ui, TesterState&) {
            ui.StartRecordFilter();
        });
    }

    QVariantList stopRecording() {
        return RunQt([](UiSession& ui, TesterState&) {
            return ui.StopRecordFilter();
        });
    }

    void replayFile(QString const& path, double speed) {
        RunQt([path, speed](UiSession& ui, TesterState& ts) {
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly))
                Raise("QML_Tester.replay: cannot open '{}'", path);
            replayEventsOn(checkWindow(ui, ts), parseEventsArray(f.readAll(), "QML_Tester.replay"), speed);
        });
    }

    void replayJson(QString const& jsonData, double speed) {
        RunQt([jsonData, speed](UiSession& ui, TesterState& ts) {
            replayEventsOn(checkWindow(ui, ts), parseEventsArray(jsonData.toUtf8(), "QML_Tester.replay_data"), speed);
        });
    }

    void setWindowIndex(int idx) {
        RunQt([idx](UiSession&, TesterState& ts) {
            auto wins = guiWindows();
            if (idx < 0 || static_cast<size_t>(idx) >= wins.size())
                Raise("QML_Tester.set_window: index {} out of range ({} windows)", idx, wins.size());
            ts.curWindow = wins[static_cast<size_t>(idx)];
            ts.curItem = nullptr;
        });
    }

    void setWindowTitle(QString const& part) {
        RunQt([part](UiSession&, TesterState& ts) {
            for (auto* w : guiWindows()) {
                if (w->title().contains(part, Qt::CaseInsensitive)) {
                    ts.curWindow = w;
                    ts.curItem = nullptr;
                    return;
                }
            }
            Raise("QML_Tester.set_window: no window matching '{}'", part);
        });
    }

    // ---- ExtraMethods (Lua-facing) ----

public:
    void set_window(QVariant arg) {
        if (gui::VariantTypeId(arg) == QMetaType::Int || gui::VariantTypeId(arg) == QMetaType::LongLong)
            setWindowIndex(arg.toInt());
        else setWindowTitle(arg.toString());
    }

    QVariantList windows() {
        return RunQt([](UiSession&, TesterState&) {
            QVariantList vl;
            for (auto* w : guiWindows()) {
                auto t = w->title();
                vl.append(t.isEmpty() ? QStringLiteral("<untitled>") : t);
            }
            return vl;
        });
    }

    /// The titles of the windows that are actually shown: a QML `Window` exists
    /// (and is findable) while hidden, so a detach/attach check looks here.
    QVariantList visibleWindows() {
        return RunQt([](UiSession&, TesterState&) {
            QVariantList vl;
            for (auto* w : guiWindows()) {
                if (!w->isVisible()) continue;
                auto t = w->title();
                vl.append(t.isEmpty() ? QStringLiteral("<untitled>") : t);
            }
            return vl;
        });
    }

    bool find(QString name) {
        return RunQt([name](UiSession& ui, TesterState& ts) {
            return findItem(ui, ts, name) != nullptr;
        });
    }

    QVariantList find_all(QString name) {
        return RunQt([name](UiSession& ui, TesterState&) {
            auto items = findItems(ui, name);
            QVariantList vl;
            vl.reserve(static_cast<int>(items.size()));
            for (auto* it : items)
                vl.append(it->objectName());
            return vl;
        });
    }

    QVariant prop(QString name, std::optional<QString> sub) {
        return RunQt([name, sub](UiSession& ui, TesterState& ts) {
            QVariant res = sub ? itemProperty(ui, ts, name, *sub) : itemProperty(ts, name);
            return PlainVariant(res, &ui);
        });
    }

    void set_prop(QString name, QVariant a, std::optional<QVariant> b) {
        RunQt([name, a, b](UiSession& ui, TesterState& ts) {
            if (b) setItemProperty(ui, ts, name, a.toString(), *b);
            else setItemProperty(ts, name, a);
        });
    }

    QVariantList center(std::optional<QString> name) {
        return RunQt([name](UiSession& ui, TesterState& ts) {
            QPointF c = name ? itemCenter(ui, ts, *name) : itemCenter(ts);
            return QVariantList{ c.x(), c.y() };
        });
    }

    void click(qreal x, qreal y, std::optional<QString> btn)    { mouseClick(x, y, btn.value_or(QStringLiteral("left"))); }
    void dblclick(qreal x, qreal y, std::optional<QString> btn) { mouseDblClick(x, y, btn.value_or(QStringLiteral("left"))); }
    void press(qreal x, qreal y, std::optional<QString> btn)    { mousePress(x, y, btn.value_or(QStringLiteral("left"))); }
    void release(qreal x, qreal y, std::optional<QString> btn)  { mouseRelease(x, y, btn.value_or(QStringLiteral("left"))); }
    void replay(QString path, std::optional<double> speed)      { replayFile(path, speed.value_or(1.0)); }
    void replay_data(QString json, std::optional<double> speed) { replayJson(json, speed.value_or(1.0)); }

    void click_item(std::optional<QString> name) {
        RunQt([name](UiSession& ui, TesterState& ts) {
            if (name) {
                if (!findItem(ui, ts, *name))
                    Raise("QML_Tester.click_item: item '{}' not found", *name);
            } else if (!ts.curItem) {
                Raise("QML_Tester: no current item — call :find() first");
            }
            auto c = itemCenter(ts);
            qml_test::mouseClick(ui, ts, c.x(), c.y(), QStringLiteral("left"));
        });
    }

    // key + arbitrary modifiers: the argument list itself, not a QVariantList
    // (an extra method's QVariantList parameter only sees the first argument)
    static QVariantList variantArgs(vector<Value> const& args) {
        QVariantList out;
        out.reserve(int(args.size()));
        for (auto const& v : args)
            out.push_back(ToQVariant(v));
        return out;
    }
    Value key_click(vector<Value> const& a)   { auto v = variantArgs(a); clickKey(parseKey(v.value(0)), parseMods(v, 1)); return {}; }
    Value key_press(vector<Value> const& a)   { auto v = variantArgs(a); pressKey(parseKey(v.value(0)), parseMods(v, 1), QString{}); return {}; }
    Value key_release(vector<Value> const& a) { auto v = variantArgs(a); releaseKey(parseKey(v.value(0)), parseMods(v, 1), QString{}); return {}; }

    QVariantList record_stop() { return stopRecording(); }
};

} // namespace qml_test


// ---------------------------------------------------------------------------
// CLI entry point for --gui-replay (posted to the Qt thread by the driver)
// ---------------------------------------------------------------------------

void gui::ReplayFile(QString const& path, double speed) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        Raise("--gui-replay: cannot open '{}'", path);
    auto wins = qml_test::guiWindows();
    if (wins.empty())
        Raise("--gui-replay: no QML window to replay into");
    qml_test::replayEventsOn(wins.front(), qml_test::parseEventsArray(f.readAll(), "--gui-replay"), speed);
}

void gui::RegisterQmlTester(Instance* inst) {
    using namespace radapter::qml_test;
    inst->RegisterWorker<QML_Tester>("QML_Tester", {
        {"wait",           AsExtraMethod<&QML_Tester::runWait>},
        {"process_events", AsExtraMethod<&QML_Tester::processEvents>},
        {"set_window",     AsExtraMethod<&QML_Tester::set_window>},
        {"windows",        AsExtraMethod<&QML_Tester::windows>},
        {"visible_windows", AsExtraMethod<&QML_Tester::visibleWindows>},
        {"find",           AsExtraMethod<&QML_Tester::find>},
        {"find_all",       AsExtraMethod<&QML_Tester::find_all>},
        {"prop",           AsExtraMethod<&QML_Tester::prop>},
        {"set_prop",       AsExtraMethod<&QML_Tester::set_prop>},
        {"center",         AsExtraMethod<&QML_Tester::center>},
        {"click",          AsExtraMethod<&QML_Tester::click>},
        {"dblclick",       AsExtraMethod<&QML_Tester::dblclick>},
        {"press",          AsExtraMethod<&QML_Tester::press>},
        {"release",        AsExtraMethod<&QML_Tester::release>},
        {"move",           AsExtraMethod<&QML_Tester::mouseMove>},
        {"wheel",          AsExtraMethod<&QML_Tester::mouseWheel>},
        {"click_item",     AsExtraMethod<&QML_Tester::click_item>},
        {"key_click",      AsExtraMethod<&QML_Tester::key_click>},
        {"key_press",      AsExtraMethod<&QML_Tester::key_press>},
        {"key_release",    AsExtraMethod<&QML_Tester::key_release>},
        {"type",           AsExtraMethod<&QML_Tester::typeText>},
        {"screenshot",     AsExtraMethod<&QML_Tester::doScreenshot>},
        {"gc",             AsExtraMethod<&QML_Tester::collectGarbage>},
        {"record_start",   AsExtraMethod<&QML_Tester::startRecording>},
        {"record_stop",    AsExtraMethod<&QML_Tester::record_stop>},
        {"replay",         AsExtraMethod<&QML_Tester::replay>},
        {"replay_data",    AsExtraMethod<&QML_Tester::replay_data>},
    });
}

} // namespace radapter
