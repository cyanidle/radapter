import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    visible: true
    width: 160
    height: 80
    title: "shutdown page"

    Item {
        objectName: "probe"
        property bool stopping: false
    }

    Component.onCompleted: {
        radapter.model.received.connect(function(m) {
            if (m.stop === undefined) return
            radapter.shutdown(100)
        })
    }
}
