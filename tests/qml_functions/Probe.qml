import QtQuick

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
            if (m.run === undefined) return;
            radapter.model.onDouble(m.run)
                .then(function(v) { probe.fromModel = v; })
                .catch(function(e) { probe.fromError = String(e.message); });
        });
    }
}
