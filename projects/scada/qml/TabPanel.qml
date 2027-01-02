import QtQuick 2.13

Item {
    readonly property bool isTabPanel: true
    property string title: ""
    property bool detachable: true
    property bool closable: detachable
    property bool detached: false
    property var _win: null
    anchors.fill: parent ? parent : undefined
}
