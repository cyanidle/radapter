import QtQuick 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3

Rectangle {
    id: pane
    property string title: ""
    default property alias contentItems: body.data
    color: "#ffffff"
    border.color: "#d0d0d0"
    border.width: 1
    radius: 3
    implicitWidth: 240
    implicitHeight: 120

    Rectangle {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: pane.title.length > 0 ? 28 : 0
        visible: pane.title.length > 0
        color: "#f3f4f6"

        Text {
            anchors.fill: parent
            anchors.leftMargin: 8
            verticalAlignment: Text.AlignVCenter
            text: pane.title
            font.bold: true
            elide: Text.ElideRight
        }
    }

    Item {
        id: body
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.visible ? header.bottom : parent.top
        anchors.bottom: parent.bottom
    }
}
