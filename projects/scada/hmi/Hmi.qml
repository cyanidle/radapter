import QtQuick 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3
import "../../_lib/ui"

ApplicationWindow {
    id: win
    objectName: "hmiWin"
    visible: true
    width: 640
    height: 480
    title: "Radapter HMI"

    WindowSettings { key: "hmi"; win: win; defaultWidth: 640; defaultHeight: 480 }

    readonly property var viz: (typeof visualization !== "undefined" && visualization)
                               ? visualization : ({ root: { type: "Column", children: [] } })
    readonly property var connections: viz.connections ? viz.connections : []
    property var rects: ({})

    function updateGeometry(id, x, y, w, h, type) {
        var next = {}
        for (var k in rects) next[k] = rects[k]
        next[id] = { x: x, y: y, w: w, h: h, type: type }
        rects = next
    }

    Flickable {
        anchors.fill: parent
        anchors.margins: 12
        contentWidth: width
        contentHeight: Math.max(height, tree.implicitHeight + 24)
        clip: true

        Item {
            id: surface
            objectName: "hmiSurface"
            readonly property var rects: win.rects
            width: parent.width
            height: Math.max(parent.height, tree.implicitHeight + 24)

            Node {
                id: tree
                x: 0
                y: 0
                width: surface.width
                spec: win.viz.root
                mode: "run"
                canvasItem: surface
                onGeometry: function (id, gx, gy, gw, gh, type) {
                    win.updateGeometry(id, gx, gy, gw, gh, type)
                }
            }

            PipeLayer {
                anchors.fill: parent
                rects: win.rects
                connections: win.connections
                design: false
            }
        }
    }
}
