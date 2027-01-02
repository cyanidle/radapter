import QtQuick 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3
import "tree.js" as Tree

Loader {
    id: node

    property var spec: ({})
    property string mode: "run"
    property string nodeId: spec.id ? String(spec.id) : ""
    property string selectedId: ""
    property var liveValues: undefined
    property var liveQuality: undefined
    property Item canvasItem: null

    signal selectRequested(string id)
    signal geometry(string id, real x, real y, real width, real height, string type)

    readonly property bool isSelected: nodeId.length > 0 && nodeId === selectedId
    readonly property real stretch: spec.stretch !== undefined ? Number(spec.stretch) : 0

    Layout.fillWidth: spec.fillWidth === true || stretch > 0
    Layout.fillHeight: spec.fillHeight === true
    Layout.preferredWidth: spec.preferredWidth !== undefined ? spec.preferredWidth
                         : (stretch > 0 ? stretch * 80 : implicitWidth)
    Layout.preferredHeight: spec.preferredHeight !== undefined ? spec.preferredHeight
                           : (stretch > 0 ? stretch * 80 : implicitHeight)

    readonly property var resolvedValue:
        spec.tag && liveValues && liveValues[spec.tag] !== undefined ? liveValues[spec.tag]
      : mode === "run" && spec.tag ? radapter.tags[spec.tag]
      : (mode === "design" ? designValue() : undefined)
    readonly property string resolvedQuality:
        spec.tag && liveQuality && liveQuality[spec.tag] !== undefined ? liveQuality[spec.tag]
      : mode === "run" && spec.tag ? (radapter.quality[spec.tag] || "comm_fail") : "good"

    function designValue() {
        if (spec.min !== undefined && spec.max !== undefined) return (spec.min + spec.max) / 2
        return 42
    }

    Component.onCompleted: {
        if (mode === "run" && spec.tag && radapter.tags) radapter.tags.ensure(spec.tag)
    }

    sourceComponent: Tree.isContainer(spec.type) ? containerComp : leafComp

    function report() { if (item && item.report) item.report() }
    onXChanged: report()
    onYChanged: report()

    Component {
        id: containerComp
        Item {
            id: cont
            implicitWidth: Math.max(layout.item ? layout.item.implicitWidth : 0,
                                    node.mode === "design" ? 80 : 0)
            implicitHeight: Math.max(layout.item ? layout.item.implicitHeight : 0,
                                     node.mode === "design" ? 32 : 0)

            function report() {
                if (!node.canvasItem) return
                var p = cont.mapToItem(node.canvasItem, 0, 0)
                node.geometry(node.nodeId, p.x, p.y, cont.width, cont.height, node.spec.type)
            }
            onWidthChanged: report()
            onHeightChanged: report()
            onXChanged: report()
            onYChanged: report()
            onVisibleChanged: if (visible) report()
            Component.onCompleted: report()

            MouseArea {
                z: 0
                anchors.fill: parent
                enabled: node.mode === "design"
                onClicked: node.selectRequested(node.nodeId)
            }

            Loader {
                id: layout
                z: 1
                anchors.fill: parent
                sourceComponent: Tree.isContainer(node.spec.type) && node.spec.children !== undefined
                                 ? (node.spec.type === "Flow" ? flowComp
                                    : node.spec.type === "Row" ? rowComp
                                    : node.spec.type === "Grid" ? gridComp : columnComp)
                                 : emptyComp
            }

            Component {
                id: childComp
                Loader {
                    property var childSpec: node.spec.children[index]
                    readonly property real childStretch:
                        childSpec && childSpec.stretch !== undefined ? Number(childSpec.stretch) : 0
                    readonly property bool childIsContainer: Tree.isContainer(childSpec.type)
                    readonly property bool stacked: node.spec.type !== "Row" && node.spec.type !== "Flow"
                    readonly property bool stretches: childStretch > 0
                    Layout.fillWidth: childSpec.fillWidth === true || (stretches && !stacked)
                    Layout.fillHeight: childSpec.fillHeight === true || (stretches && stacked)
                    Layout.preferredWidth: childSpec.preferredWidth !== undefined
                        ? childSpec.preferredWidth
                        : (stretches && !stacked ? childStretch * 80 : implicitWidth)
                    Layout.preferredHeight: childSpec.preferredHeight !== undefined
                        ? childSpec.preferredHeight
                        : (stretches && stacked ? childStretch * 80 : implicitHeight)
                    Layout.alignment: Qt.AlignTop | Qt.AlignLeft
                    source: Qt.resolvedUrl("Node.qml")
                    onXChanged: if (item) item.report()
                    onYChanged: if (item) item.report()
                    onLoaded: {
                        item.mode = Qt.binding(function () { return node.mode })
                        item.selectedId = Qt.binding(function () { return node.selectedId })
                        item.liveValues = Qt.binding(function () { return node.liveValues })
                        item.liveQuality = Qt.binding(function () { return node.liveQuality })
                        item.canvasItem = Qt.binding(function () { return node.canvasItem })
                        item.selectRequested.connect(function (id) { node.selectRequested(id) })
                        item.geometry.connect(function (id, x, y, w, h, t) {
                            node.geometry(id, x, y, w, h, t)
                        })
                        item.spec = Qt.binding(function () { return node.spec.children[index] })
                    }
                }
            }

            Component {
                id: rowComp
                RowLayout {
                    spacing: node.spec.spacing !== undefined ? node.spec.spacing : 6
                    Repeater {
                        model: node.spec.children ? node.spec.children.length : 0
                        delegate: childComp
                    }
                }
            }

            Component {
                id: columnComp
                ColumnLayout {
                    spacing: node.spec.spacing !== undefined ? node.spec.spacing : 6
                    Repeater {
                        model: node.spec.children ? node.spec.children.length : 0
                        delegate: childComp
                    }
                }
            }

            Component {
                id: flowComp
                Flow {
                    spacing: node.spec.spacing !== undefined ? node.spec.spacing : 6
                    flow: Flow.LeftToRight
                    Repeater {
                        model: node.spec.children ? node.spec.children.length : 0
                        delegate: Loader {
                            property var childSpec: node.spec.children[index]
                            width: childSpec.preferredWidth !== undefined ? childSpec.preferredWidth : implicitWidth
                            height: childSpec.preferredHeight !== undefined ? childSpec.preferredHeight : implicitHeight
                            source: Qt.resolvedUrl("Node.qml")
                            onXChanged: if (item) item.report()
                            onYChanged: if (item) item.report()
                            onLoaded: {
                                item.mode = Qt.binding(function () { return node.mode })
                                item.selectedId = Qt.binding(function () { return node.selectedId })
                                item.liveValues = Qt.binding(function () { return node.liveValues })
                                item.liveQuality = Qt.binding(function () { return node.liveQuality })
                                item.canvasItem = Qt.binding(function () { return node.canvasItem })
                                item.selectRequested.connect(function (id) { node.selectRequested(id) })
                                item.geometry.connect(function (id, x, y, w, h, t) {
                                    node.geometry(id, x, y, w, h, t)
                                })
                                item.spec = Qt.binding(function () { return node.spec.children[index] })
                            }
                        }
                    }
                }
            }

            Component {
                id: emptyComp
                Item { implicitWidth: 60; implicitHeight: 30 }
            }

            Component {
                id: gridComp
                GridLayout {
                    rowSpacing: node.spec.spacing !== undefined ? node.spec.spacing : 6
                    columnSpacing: node.spec.spacing !== undefined ? node.spec.spacing : 6
                    flow: GridLayout.LeftToRight
                    columns: node.spec.columns !== undefined ? node.spec.columns : 2
                    Repeater {
                        model: node.spec.children ? node.spec.children.length : 0
                        delegate: childComp
                    }
                }
            }

            Rectangle {
                z: 2
                anchors.fill: parent
                color: "transparent"
                border.color: node.isSelected ? "#2196f3" : "#e0e0e0"
                border.width: node.isSelected ? 2 : 1
                visible: node.mode === "design"
            }
        }
    }

    Component {
        id: leafComp
        Item {
            id: leaf
            implicitWidth: node.spec.type === "Spacer" ? 60 : (w.item ? w.item.implicitWidth : 120)
            implicitHeight: node.spec.type === "Spacer" ? 30 : (w.item ? w.item.implicitHeight : 60)
            width: implicitWidth
            height: implicitHeight

            function report() {
                if (!node.canvasItem) return
                var p = leaf.mapToItem(node.canvasItem, 0, 0)
                node.geometry(node.nodeId, p.x, p.y, leaf.width, leaf.height, node.spec.type)
            }
            onWidthChanged: report()
            onHeightChanged: report()
            onXChanged: report()
            onYChanged: report()
            Component.onCompleted: report()

            Loader {
                id: w
                anchors.fill: parent
                source: node.spec.type && node.spec.type !== "Spacer"
                        ? Qt.resolvedUrl(node.spec.type + ".qml") : ""
                onLoaded: {
                    item.spec = Qt.binding(function () { return node.spec })
                    item.value = Qt.binding(function () { return node.resolvedValue })
                    item.quality = Qt.binding(function () { return node.resolvedQuality })
                    if ("mode" in item) item.mode = Qt.binding(function () { return node.mode })
                    if ("live" in item) item.live = Qt.binding(function () { return node.liveValues !== undefined })
                }
            }

            Rectangle {
                anchors.fill: parent
                visible: node.mode === "design" && node.spec.type === "Spacer"
                color: "#fafafa"
                border.color: "#bbb"
                border.width: 1
                Canvas {
                    anchors.fill: parent
                    onPaint: {
                        var ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        ctx.strokeStyle = "#d0d0d0"
                        ctx.lineWidth = 1
                        for (var x = -height; x < width; x += 8) {
                            ctx.beginPath()
                            ctx.moveTo(x, height)
                            ctx.lineTo(x + height, 0)
                            ctx.stroke()
                        }
                    }
                    onVisibleChanged: if (visible) requestPaint()
                }
                Text {
                    anchors.centerIn: parent
                    text: "spacer"
                    color: "#999"
                    font.pixelSize: 10
                }
            }

            Rectangle {
                anchors.fill: parent
                anchors.margins: -2
                color: "transparent"
                border.color: "#2196f3"
                border.width: 2
                radius: 3
                visible: node.mode === "design" && node.isSelected
            }

            MouseArea {
                z: 1
                anchors.fill: parent
                enabled: node.mode === "design"
                onClicked: node.selectRequested(node.nodeId)
            }
        }
    }
}
