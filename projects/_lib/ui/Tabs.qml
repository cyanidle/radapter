import QtQuick 2.13
import QtQuick.Window 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3

Item {
    id: tabs

    property var appWindow: null
    property var panelList: []
    property int activeIndex: 0
    readonly property int barHeight: 34

    default property alias panelData: holder.data

    Component.onCompleted: Qt.callLater(collect)

    function collect() {
        var arr = []
        for (var i = 0; i < holder.children.length; i++)
            if (holder.children[i].isTabPanel) arr.push(holder.children[i])
        panelList = arr
        if (activeIndex >= arr.length) activeIndex = 0
        place()
    }

    function select(i) {
        if (i < 0 || i >= panelList.length) return
        var p = panelList[i]
        if (p.detached) { raiseWindow(p); return }
        if (activeIndex === i) return
        activeIndex = i
        radapter.note("tabs:switched|" + p.title)
        place()
    }

    function selectPanel(p) { select(panelList.indexOf(p)) }

    function place() {
        for (var i = 0; i < panelList.length; i++) {
            var p = panelList[i]
            if (p.detached) continue
            if (p.parent !== body) p.parent = body
            p.visible = i === activeIndex
        }
    }

    function detachPanel(p) {
        if (!p || !p.detachable || p.detached) return
        var win = floatComp.createObject(null, { panel: p })
        var originX = appWindow ? appWindow.x : 100
        var originY = appWindow ? appWindow.y : 100
        win.x = originX + 40
        win.y = originY + 40
        p.detached = true
        p._win = win
        p.parent = win.body
        p.visible = true
        radapter.note("tabs:detached|" + p.title)
        win.show()
        win.raise()
        win.requestActivate()
        if (activeIndex === panelList.indexOf(p)) selectFirstDocked()
        place()
    }

    function redockPanel(p) {
        if (!p || !p.detached) return
        p.detached = false
        p._win = null
        p.parent = body
        activeIndex = panelList.indexOf(p)
        radapter.note("tabs:redocked|" + p.title)
        place()
    }

    function selectFirstDocked() {
        for (var i = 0; i < panelList.length; i++)
            if (!panelList[i].detached) { activeIndex = i; break }
    }

    function raiseWindow(p) {
        if (!p._win) return
        if (p._win.visibility === Window.Minimized) p._win.visibility = Window.Windowed
        p._win.raise()
        p._win.requestActivate()
    }

    Component {
        id: floatComp

        ApplicationWindow {
            id: win

            property var panel
            property alias body: bodyItem
            width: 820
            height: 580
            title: panel ? panel.title : ""
            onClosing: {
                var p = panel
                panel = null
                if (p && p.detached) tabs.redockPanel(p)
                Qt.callLater(destroy)
            }

            WindowSettings {
                key: "floatTab/" + (win.panel ? win.panel.title : "unknown")
                win: win
                defaultWidth: 820
                defaultHeight: 580
            }

            header: ToolBar {
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    Label { text: win.title; font.bold: true }
                    Item { Layout.fillWidth: true }
                    Button {
                        objectName: "redockBtn"
                        text: "Dock back"
                        onClicked: win.close()
                    }
                }
            }

            Item {
                id: bodyItem
                anchors.fill: parent
            }
        }
    }

    Rectangle {
        id: bar

        anchors { left: parent.left; right: parent.right; top: parent.top }
        height: tabs.barHeight
        color: "#ececec"

        Row {
            anchors.fill: parent
            anchors.leftMargin: 4
            spacing: 2

            Repeater {
                model: tabs.panelList

                delegate: Rectangle {
                    objectName: "tab_" + modelData.title
                    height: bar.height
                    width: label.implicitWidth + (modelData.detachable ? 48 : 22)
                    color: modelData.detached ? "#f0f0f0"
                           : (index === tabs.activeIndex ? "#ffffff" : "#e2e2e2")
                    border.color: "#cfcfcf"
                    border.width: 1

                    Text {
                        id: label
                        anchors.verticalCenter: parent.verticalCenter
                        x: 10
                        text: modelData.title
                        font.bold: index === tabs.activeIndex && !modelData.detached
                        font.italic: modelData.detached
                        color: index === tabs.activeIndex && !modelData.detached ? "#1565c0" : "#555"
                    }

                    MouseArea {
                        anchors.fill: parent
                        onClicked: tabs.select(index)
                    }

                    Rectangle {
                        objectName: "tabout_" + modelData.title
                        visible: modelData.detachable
                        anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter }
                        width: 16
                        height: 16
                        radius: 3
                        color: outMouse.containsMouse ? "#d5d5d5" : "transparent"

                        Text {
                            anchors.centerIn: parent
                            text: modelData.detached ? "⮌" : "⤢"
                            font.pixelSize: 11
                            color: "#666"
                        }

                        MouseArea {
                            id: outMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            onClicked: {
                                if (modelData.detached) tabs.redockPanel(modelData)
                                else tabs.detachPanel(modelData)
                            }
                        }
                    }
                }
            }
        }
    }

    Item {
        id: body
        anchors { left: parent.left; right: parent.right; top: bar.bottom; bottom: parent.bottom }
    }

    Item {
        id: holder
        visible: false
        width: 1
        height: 1
    }
}
