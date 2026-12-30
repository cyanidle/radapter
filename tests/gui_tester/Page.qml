import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    visible: true
    width: 400
    height: 300
    title: "tester page"

    Item {
        id: probe
        objectName: "probe"
        property string text: "init"
        property int count: 0
        property int clicks: 0
        property int dblclicks: 0
        property int presses: 0
        property int releases: 0
        property int moves: 0
        property int wheel: 0
        property int keys: 0
        property int keyreleases: 0
        property int lastKey: 0
        property int lastMods: 0
        property string keyText: ""
        property int lastBtn: 0
        property real mx: 0
        property real my: 0
        property string inputText: ""
        property bool gotFromLua: false
        property var fromLuaValue: 0
        property string tagT1: radapter.tags ? String(radapter.tags["tg.cli:t1"]) : "no-tags"
        property string tagQ1: radapter.quality ? String(radapter.quality["tg.cli:t1"]) : "no-tags"
        property string tagT2: radapter.tags ? String(radapter.tags["tg.srv:nested:x"]) : "no-tags"
    }

    MouseArea {
        objectName: "area"
        anchors.fill: parent
        focus: true
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
        onClicked: function(mouse) { probe.clicks += 1; probe.lastBtn = mouse.button }
        onDoubleClicked: probe.dblclicks += 1
        onPressed: function(mouse) { probe.presses += 1; probe.lastBtn = mouse.button }
        onReleased: probe.releases += 1
        onPositionChanged: function(mouse) { probe.moves += 1; probe.mx = mouse.x; probe.my = mouse.y }
        onWheel: function(wheel) { probe.wheel += wheel.angleDelta.y }
        Keys.onPressed: function(event) {
            probe.keys += 1
            probe.lastKey = event.key
            probe.lastMods = event.modifiers
            probe.keyText = event.text
        }
        Keys.onReleased: probe.keyreleases += 1

        TextInput {
            objectName: "input"
            x: 20; y: 20; width: 200; height: 30
            onTextChanged: probe.inputText = text
        }
    }

    Item { objectName: "dup"; width: 10; height: 10 }
    Item { objectName: "dup"; width: 10; height: 10 }

    Component.onCompleted: {
        radapter.model.ensure("rootValue")
        if (radapter.tags) {
            radapter.tags.ensure("tg.cli:t1")
            radapter.tags.ensure("tg.cli:t1")
            radapter.tags.ensure("tg.srv:nested:x")
        }
        radapter.model.received.connect(function(m) {
            if (m.fromLua !== undefined) {
                probe.gotFromLua = true
                probe.fromLuaValue = m.fromLua
                radapter.model.branch("regs").enable = m.fromLua
                radapter.model.branch("regs").send({ ping: 1 })
                radapter.model.rootValue = "written"
            }
            if (m.note !== undefined) {
                radapter.note({ mark: m.note })
            }
        })
    }
}
