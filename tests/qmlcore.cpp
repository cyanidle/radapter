// Compiler slice test: the shared QML subset compiles into a JS factory module
// and the runtime resource ships with the library. Structural checks only — the
// emitted JS runs against the runtime in the browser/engine slice.

#include "radapter/qmlcore.hpp"
#include <cstdio>
#include <stdexcept>
#include <utility>

static int failures = 0;

struct Text {
    std::string s;
    bool contains(char const* part) const { return s.find(part) != std::string::npos; }
};

static Text wrap(std::string s) { return Text{std::move(s)}; }

static void check(bool ok, char const* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

int main() {
    using radapter::qmlcore::Compile;
    using radapter::qmlcore::RuntimeSource;

    auto js = wrap(Compile(R"(
import QtQuick;

Item {
    id: panel;
    property var view;
    property string title: "shared panel";
    signal ping;

    function label() {
        return title + ": " + (view ? "v" : "-");
    }

    Row {
        Text { text: panel.title; }
        Text { text: " PoC marker"; }
    }
}
)", "PoCPanel"));

    check(js.contains("__qc.def(\"PoCPanel\", function(__qc, parent)"), "module name");
    check(js.contains("__qc.el(\"Item\", parent)"), "root element");
    check(js.contains("var panel = root;"), "id declared before bindings");
    check(js.contains("__qc.prop(root, \"view\", undefined);"), "uninitialized property");
    check(js.contains("__qc.bind(root, \"title\""), "property initializer is a binding");
    check(js.contains("__qc.signal(root, \"ping\");"), "signal");
    check(js.contains("root[\"label\"] = function()"), "function");
    check(js.contains("root[\"title\"]"), "bare property reads are qualified");
    check(js.contains("__qc.el(\"Row\", root)"), "child element");
    check(js.contains("__qc.el(\"Text\", child1)"), "nested child");
    check(js.contains("__qc.bind(child2, \"text\""), "binding on a child");
    check(js.contains("}, [panel]);"), "binding deps name the id it reads");
    check(js.contains("return root;"), "factory returns the root");

    bool raised = false;
    try {
        Compile("Item { property }", "bad.qml");
    } catch (std::exception& e) {
        raised = true;
    }
    check(raised, "a syntax error raises");

    // A value that runs into the next property (no ';' terminator) must fail
    // loudly: it compiles into valid-looking but wrong JS otherwise.
    raised = false;
    try {
        Compile("Item { property int first: 1\n property int second: 2 }", "missing.qml");
    } catch (std::exception& e) {
        raised = true;
    }
    check(raised, "an unterminated value raises");

    // … while a ternary at the value's top level is fine (its ':' is not a
    // property name).
    auto ternary = wrap(Compile("Item { property int first: 1; property bool on: first > 0 ? true : false; }",
                           "ternary.qml"));
    check(ternary.contains("?"), "a top-level ternary compiles");


    // The shared-UI slice: anchors, dotted names, a repeater delegate, ids and
    // the deferral of Component.onCompleted.
    auto shared = wrap(Compile(R"(
import QtQuick;

Item {
    id: panel;
    readonly property bool ready: true;
    property real targetMax: 5.0;

    ListModel { id: model1; }

    Column {
        id: column;
        anchors.fill: parent;
        spacing: 4;

        Repeater {
            model: model1;
            delegate: Text {
                width: column.width;
                text: model.label;
            }
        }
    }

    Text {
        id: hint;
        anchors.top: column.bottom;
        anchors.left: parent.left;
        font.pixelSize: 12;
        text: panel.targetMax > 0 ? "on" : "off";
    }

    Component.onCompleted: { panel.targetMax = 1.0; }
}
)", "Shared"));

    check(shared.contains("\"anchors.fill\", \"parent\""), "parent anchors are markers");
    check(shared.contains("\"anchors.top\", \"column.bottom\""),
          "a sibling anchor keeps its id and line");
    check(shared.contains("__qc.ids(root, {"), "the id table is registered");
    check(shared.contains("\"panel\": panel"), "the id table names the ids");
    check(shared.contains("__qc.comp(function(__qc, parent) {"),
          "a repeater delegate is a component factory");
    check(shared.contains("[\"model\"].label"),
          "a delegate reads model roles through the delegate node");
    check(shared.contains("__qc.bind(root, \"ready\", function()"), "readonly is tolerated");
    check(shared.contains("\"font.pixelSize\""), "a dotted property name");
    check(shared.contains("__qc.onCompleted(root, function() {"), "onCompleted is deferred");

    // An unqualified call to another method of the same component: QML resolves
    // it in the component's scope, JS must reach it through the root node.
    auto methods = wrap(Compile(R"(
import QtQuick;

Item {
    property real value: 0.0;

    function clampToStep(v) { return v; }
    function applyValue(next) { value = clampToStep(next); }
}
)", "Methods"));
    check(methods.contains("root[\"clampToStep\"](next)"),
          "a call to a sibling method goes through the root node");
    check(!methods.contains("clampToStep(next)"),
          "no bare call to a sibling method survives");

    // … unless the block declares the name itself: a local shadows the method.
    auto localFn = wrap(Compile(R"(
import QtQuick;

Item {
    function f() { return 0; }
    function g() { var f = function() { return 1; }; return f(); }
}
)", "LocalFn"));
    check(!localFn.contains("root[\"f\"]()"), "a local function shadows the component's method");

    // A `{ … }` property initializer is a block expression with its own return,
    // as in Qt Quick: wrapping it in `return (…)` is a syntax error on the page
    auto block = wrap(Compile(R"(
import QtQuick;

Item {
    property var status;

    Text {
        text: {
            var s = panel.status;
            if (!s) return "none";
            return "driving";
        }
    }
}
)", "Block"));
    check(block.contains("__qc.bind(child1, \"text\", function() {"),
          "a block binding becomes the function body");
    check(!block.contains("return ({var"), "a block binding is not wrapped as a value");

    // A `function(...) { … }` value is a literal: its body closes it, so a
    // property may follow without a ';' (native QML allows exactly that)
    auto funValue = wrap(Compile(R"(
import QtQuick;

Item {
    property var send;
    Text { text: "a"; }
    Item {
        x: function() { return 1; }
        y: 2;
    }
}
)", "FunValue"));
    check(funValue.contains("__qc.bind(child2, \"x\", function() { return (function()"),
          "a function literal is a value like any other");
    check(funValue.contains("__qc.bind(child2, \"y\""), "a property after a function value parses");

    auto runtime = wrap(RuntimeSource());
    check(runtime.contains("__qc"), "runtime source is embedded");
    check(runtime.contains("initTimer") && runtime.contains("syncTimer"),
          "the runtime drives a Timer like the native one");
    check(runtime.contains("keys: function") && runtime.contains("global.Qt = keys"),
          "Keys handlers and the Qt key codes exist on the page");
    check(runtime.contains("anchorBox") && runtime.contains("absoluteOf"),
          "an anchor id is resolved in the anchoring node's parent space");
    // one layout per subtree: a request per node rendered the root per element
    // and made a 15-row rebuild take seconds (see docs/qml-web.md)
    check(runtime.contains("attachTree") && runtime.contains("suspendLayout"),
          "a subtree is attached and rebuilt with a single layout request");
    check(runtime.contains("bind: function"), "runtime implements bindings");
    check(runtime.contains("attach"), "runtime knows how to render");
    // what a panel with a canvas needs: Qt-shaped mouse events, the Qt colour
    // and cursor names, binary payloads over the json hub, and a file dialog
    check(runtime.contains("mouseOf") && runtime.contains("LeftButton"),
          "mouse events are Qt-shaped (button, buttons, modifiers, accepted)");
    check(runtime.contains("rgba = function") && runtime.contains("PointingHandCursor"),
          "Qt.rgba and the cursor names exist on the page");
    check(runtime.contains("b64ToBytes") && runtime.contains("bytesToB64")
              && runtime.contains("__bytes"),
          "a binary payload rides the json hub as {__bytes}");
    check(runtime.contains("initFileDialog") && runtime.contains("dialogFiles"),
          "a FileDialog is the browser's own picker");
    check(runtime.contains("sourceName: function"),
          "the page's tr lookup names cart identifiers like the desktop's");
    check(runtime.contains("Window: \"div\"") && runtime.contains("ApplicationWindow: \"div\""),
          "a window is the page: a window-rooted file mounts as-is");
    // a hub push applies only the keys it carries: re-applying the namespace per
    // message re-decodes an unchanged costmap and repaints the map (see
    // docs/qml-web.md for the CDP measurement)
    check(runtime.contains("pushed[key] === raw"),
          "the bridge skips a key whose value did not change");

    if (failures) {
        return 1;
    }
    std::printf("qmlcore: ok (%d bytes compiled)\n", int(js.s.size()));
    return 0;
}
