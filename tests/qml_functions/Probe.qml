import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    visible: true
    width: 320
    height: 120
    title: "qml functions"

    Item {
        id: probe
        objectName: "probe"
        property string fromProp: ""
        property int fromModel: -1
        property string fromError: ""
    }

    Component.onCompleted: {
        greet("world").then(function(v) { probe.fromProp = v });
        radapter.model.received.connect(function(m) {
            if (m.ask !== undefined) {
                sendCall(m.ask);
                return;
            }
            if (m.run === undefined) return;
            radapter.model.onDouble(m.run)
                .then(function(v) { probe.fromModel = v; })
                .catch(function(e) { probe.fromError = String(e.message); });
        });
    }

    // the reverse direction: functions created here cross to Lua in a message
    function sendCall(kind) {
        var probe = { kind: kind };
        if (kind === "value") {
            probe.fn = function(x) { return x + 1 };
        } else if (kind === "promise") {
            probe.fn = function(x) { return Promise.resolve(x * 6) };
        } else if (kind === "error") {
            probe.fn = function() { throw new Error("nope") };
        } else if (kind === "pending") {
            probe.fn = function() { return new Promise(function() {}) };
        } else if (kind === "nested") {
            probe.list = [{ fn: function(s) { return s + "!" } }];
        }
        radapter.model.send({ call: probe });
    }
}
