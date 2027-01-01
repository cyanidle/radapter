import QtQuick 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3

Item {
    id: panel
    readonly property bool isDockPanel: true
    property string title: ""
    property string side: "right"
    property string homeSide: "right"
    property var host: null
    property var _win: null
    property bool minimized: false
    readonly property int headerH: 28

    onMinimizedChanged: if (host) host.relayout()

    Rectangle {
        anchors.fill: parent
        color: "#fafafa"
        border.color: "#cfd8dc"; border.width: 1
    }

    Rectangle {
        id: headerBar
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: panel.headerH

        color: dragHandle.drag.active ? "#cfd8dc" : "#eceff1"
        border.color: "#cfd8dc"; border.width: 1
        RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 2
                spacing: 6
                Text { text: "⠿"; color: "#90a4ae"; font.pixelSize: 14 }
                Label {
                    text: panel.title
                    font.bold: true
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                }
                ToolButton {
                    text: panel.minimized ? "＋" : "－"
                    padding: 4
                    ToolTip.text: panel.minimized ? "Restore" : "Minimize"; ToolTip.visible: hovered
                    onClicked: {
                        panel.minimized = !panel.minimized
                        radapter.note(panel.minimized ? "dock:minimized|" + panel.title
                                                       : "dock:restored|" + panel.title)
                    }
                }
            }
            MouseArea {
                id: dragHandle
                anchors.fill: parent
                anchors.rightMargin: 28
                cursorShape: Qt.OpenHandCursor

                drag.target: dragProxy
                onPressed: panel.host.beginPanelDrag(panel)
                onPositionChanged: {
                    var g = mapToGlobal(mouse.x, mouse.y)
                    panel.host.updatePanelDrag(g.x, g.y)
                }
                onReleased: panel.host.endPanelDrag()
            }
        Item { id: dragProxy }
    }
    Item {
        id: body
        anchors.top: headerBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        visible: !panel.minimized
        clip: true
    }

    default property alias content: body.data
}
