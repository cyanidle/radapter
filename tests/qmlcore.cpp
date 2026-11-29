// Compiler slice test: the shared QML subset compiles into a JS factory module
// and the runtime resource ships with the library. Structural checks only — the
// emitted JS runs against the runtime in the browser/engine slice.

#include "radapter/qmlcore.hpp"
#include <cstdio>
#include <stdexcept>

static int failures = 0;

static void check(bool ok, char const* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

int main() {
    using radapter::qmlcore::Compile;
    using radapter::qmlcore::RuntimeSource;

    auto js = Compile(R"(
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
)", "PoCPanel");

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

    auto runtime = RuntimeSource();
    check(runtime.contains("__qc"), "runtime source is embedded");
    check(runtime.contains("bind: function"), "runtime implements bindings");
    check(runtime.contains("attach"), "runtime knows how to render");

    if (failures) {
        return 1;
    }
    std::printf("qmlcore: ok (%d bytes compiled)\n", int(js.size()));
    return 0;
}
