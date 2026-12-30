import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    id: win
    visible: true
    width: 240
    height: 160
    title: "record page"

    Item {
        id: state
        objectName: "state"
        property int clicks: 0
    }

    Rectangle {
        objectName: "btn"
        x: 40; y: 40; width: 100; height: 60
        color: "steelblue"
        MouseArea {
            anchors.fill: parent
            onClicked: {
                state.clicks += 1
                radapter.model.send({ clicked: state.clicks })
            }
        }
    }

    Component.onCompleted: {
        radapter.note({ step: "loaded" })
        radapter.model.received.connect(function(m) {
            if (m.close !== undefined) win.close()
        })
    }
}
