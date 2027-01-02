import QtQuick 2.7
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

Item {
    id: graph
    objectName: "workerGraph"
    focus: true

    property var context: null
    property string selected: ""
    property var connectableTypes: []
    property var liveValues: ({})
    property bool runnerLive: false

    property bool linking: false
    property real linkX1: 0
    property real linkY1: 0
    property real linkX2: 0
    property real linkY2: 0
    readonly property real linkAngle: Math.atan2(linkY2 - linkY1, linkX2 - linkX1) * 180 / Math.PI

    property var cardItems: ({})

    onSelectedChanged: repaintArrows()

    Connections {
        target: graph.context
        function onPipesChanged() { graph.repaintArrows() }
    }

    property string linkFrom: ""
    property string linkTarget: ""
    readonly property string pipesText: JSON.stringify(context && context.pipes ? context.pipes : [])

    signal nodeClicked(string name)
    signal nodeRemoved(string name)
    signal selectionCleared()

    function isConnectable(name) {
        if (!name.length) return false
        var o = context ? context.get(name) : undefined
        if (o === undefined) return false
        if (connectableTypes.length === 0) return true
        return connectableTypes.indexOf(o.type) >= 0
    }
    function beginPipe(from, to) { dirPopup.begin(from, to) }

    function cardAt(x, y) {
        for (var name in cardItems) {
            var it = cardItems[name]
            if (!it) continue
            var p = it.mapToItem(graph, 0, 0)
            if (x >= p.x && y >= p.y && x <= p.x + it.width && y <= p.y + it.height) return name
        }
        return ""
    }
    function nubPressed(name, item) {
        var p = item.mapToItem(graph, item.width / 2, item.height / 2)
        linkFrom = name
        linkTarget = ""
        linkX1 = p.x
        linkY1 = p.y
        linkX2 = p.x
        linkY2 = p.y
        linking = true
    }
    function nubMoved(x, y) {
        if (!linking) return
        linkX2 = x
        linkY2 = y
        var hit = cardAt(x, y)
        linkTarget = hit !== linkFrom && isConnectable(hit) ? hit : ""
    }
    function nubReleased(x, y) {
        if (!linking) return
        nubMoved(x, y)
        linking = false
        var from = linkFrom
        var to = linkTarget
        linkFrom = ""
        linkTarget = ""
        if (from && to) beginPipe(from, to)
    }
    function cancelLink() {
        linking = false
        linkFrom = ""
        linkTarget = ""
    }
    function clearSelection() { selected = ""; selectionCleared(); radapter.note("graph:selection_cleared") }

    function registerCard(name, item) { cardItems[name] = item; repaintArrows() }

    function unregisterCard(name, item) {
        if (cardItems[name] === item) { delete cardItems[name]; repaintArrows() }
    }

    function repaintArrows() { arrowBelow.requestPaint(); arrowAbove.requestPaint() }

    function pairKey(p) { return p.from < p.to ? p.from + "|" + p.to : p.to + "|" + p.from }
    function drawArrows(canvas, c, wantSelected) {
        c.clearRect(0, 0, canvas.width, canvas.height)
        if (!context) return
        var ps = context.pipes
        var total = ({}), running = ({})
        for (var t = 0; t < ps.length; t++) { var kt = pairKey(ps[t]); total[kt] = (total[kt] || 0) + 1 }
        for (var i = 0; i < ps.length; i++) {
            var p = ps[i]
            var k = pairKey(p)
            var gi = (running[k] || 0); running[k] = gi + 1
            var sel = (selected === p.from || selected === p.to)
            if (sel !== wantSelected) continue
            var a = cardItems[p.from], b = cardItems[p.to]
            if (!a || !b) continue
            var ca = a.mapToItem(canvas, a.width / 2, a.height / 2)
            var cb = b.mapToItem(canvas, b.width / 2, b.height / 2)
            var pa = edgePoint(ca, a.width, a.height, cb)
            var pb = edgePoint(cb, b.width, b.height, ca)

            var off = (gi - (total[k] - 1) / 2) * 12
            var dx = pb.x - pa.x, dy = pb.y - pa.y, len = Math.sqrt(dx * dx + dy * dy) || 1
            var ox = -dy / len * off, oy = dx / len * off
            pa.x += ox; pa.y += oy; pb.x += ox; pb.y += oy
            c.globalAlpha = sel ? 1.0 : 0.4
            c.strokeStyle = sel ? "#1e88e5" : "#9e9e9e"
            c.fillStyle = c.strokeStyle
            c.lineWidth = sel ? 2.5 : 1.5
            c.beginPath(); c.moveTo(pa.x, pa.y); c.lineTo(pb.x, pb.y); c.stroke()
            drawHead(c, pa.x, pa.y, pb.x, pb.y)
        }
        c.globalAlpha = 1.0
    }

    function edgePoint(center, w, h, toward) {
        var dx = toward.x - center.x, dy = toward.y - center.y
        if (Math.abs(dx) < 1e-6 && Math.abs(dy) < 1e-6) return center
        var hw = w / 2 + 2, hh = h / 2 + 2
        var sx = Math.abs(dx) > 1e-6 ? hw / Math.abs(dx) : 1e9
        var sy = Math.abs(dy) > 1e-6 ? hh / Math.abs(dy) : 1e9
        var s = Math.min(sx, sy)
        return { x: center.x + dx * s, y: center.y + dy * s }
    }
    function drawHead(c, x1, y1, x2, y2) {
        var ang = Math.atan2(y2 - y1, x2 - x1)
        var len = 9, spread = 0.5
        c.beginPath()
        c.moveTo(x2, y2)
        c.lineTo(x2 - len * Math.cos(ang - spread), y2 - len * Math.sin(ang - spread))
        c.lineTo(x2 - len * Math.cos(ang + spread), y2 - len * Math.sin(ang + spread))
        c.closePath(); c.fill()
    }

    readonly property var groups: {
        var objs = context ? context.objects : ({})
        var byType = ({})
        for (var name in objs) {
            var t = objs[name].type
            if (byType[t] === undefined) byType[t] = []
            byType[t].push(name)
        }
        var types = Object.keys(byType).sort()
        var out = []
        for (var i = 0; i < types.length; i++) {
            byType[types[i]].sort()
            out.push({ type: types[i], names: byType[types[i]] })
        }
        return out
    }

    function nodeActivated(name) {
        graph.selected = name
        graph.forceActiveFocus()
        nodeClicked(name)
        radapter.note("graph:node_selected|" + name)
    }
    function removeNode(name) {
        radapter.note("graph:node_removed|" + name)
        context.remove(name)
        if (selected === name) selected = ""
        nodeRemoved(name)
    }

    Keys.onEscapePressed: {
        if (graph.linking) graph.cancelLink()
        else if (!dirPopup.opened) graph.clearSelection()
    }

    Rectangle {
        anchors.fill: parent
        color: "#f4f4f4"
        border.color: "#ccc"
        border.width: 1
        radius: 4

        Label {
            anchors.centerIn: parent
            visible: graph.groups.length === 0
            text: "No workers yet — add one above"
            color: "#999"
        }

        Row {
            z: 3
            visible: graph.groups.length > 0
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 8
            spacing: 4
            Rectangle {
                width: 10; height: 10; radius: 5
                color: graph.runnerLive ? "#43a047" : "#bdbdbd"
                anchors.verticalCenter: parent.verticalCenter
            }
            Label {
                text: graph.runnerLive ? "LIVE" : "OFFLINE"
                color: graph.runnerLive ? "#43a047" : "#9e9e9e"
                font.bold: true
                anchors.verticalCenter: parent.verticalCenter
            }
        }

        ScrollView {
            anchors.fill: parent
            anchors.margins: 8
            clip: true

            Item {
                id: scrollContent
                implicitWidth: graph.width - 32
                implicitHeight: col.implicitHeight

                Canvas {
                    id: arrowBelow
                    anchors.fill: parent
                    z: 0
                    onPaint: graph.drawArrows(arrowBelow, getContext("2d"), false)
                }

            ColumnLayout {
                id: col
                z: 1
                width: scrollContent.width
                spacing: 10

                Repeater {
                    model: graph.groups
                    delegate: ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        property var group: modelData

                        onYChanged: graph.repaintArrows()
                        onXChanged: graph.repaintArrows()

                        Label {
                            text: group.type + "  (" + group.names.length + ")"
                            font.bold: true
                            font.pixelSize: 12
                            color: "#555"
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            Repeater {
                                model: group.names
                                delegate: nodeCard
                            }
                        }
                    }
                }
            }

                Canvas {
                    id: arrowAbove
                    anchors.fill: parent
                    z: 2
                    onPaint: graph.drawArrows(arrowAbove, getContext("2d"), true)
                }
            }
        }
    }

    Canvas {
        id: linkCanvas
        anchors.fill: parent
        visible: graph.linking
        onPaint: {
            var c = getContext("2d")
            c.clearRect(0, 0, width, height)
            if (!graph.linking) return
            c.strokeStyle = "#fb8c00"
            c.fillStyle = "#fb8c00"
            c.lineWidth = 2
            c.lineCap = "round"
            c.beginPath()
            c.moveTo(graph.linkX1, graph.linkY1)
            c.lineTo(graph.linkX2, graph.linkY2)
            c.stroke()
            graph.drawHead(c, graph.linkX1, graph.linkY1, graph.linkX2, graph.linkY2)
        }
        Connections {
            target: graph
            function onLinkX2Changed()  { linkCanvas.requestPaint() }
            function onLinkY2Changed()  { linkCanvas.requestPaint() }
            function onLinkingChanged() { linkCanvas.requestPaint() }
        }
    }

    Component {
        id: nodeCard
        Rectangle {
            id: card
            objectName: "card_" + nodeName
            property string nodeName: modelData
            property bool connectable: graph.isConnectable(nodeName)
            readonly property string typeName: {
                var o = graph.context ? graph.context.get(nodeName) : undefined
                return o ? o.type : ""
            }

            property int conns: graph.context ? graph.context.connectionCount(nodeName) : 0
            property var missing: graph.context ? graph.context.missingRequired(nodeName) : []
            property bool invalid: missing.length > 0

            width: 168
            height: 58
            radius: 6

            Component.onCompleted: graph.registerCard(nodeName, card)
            Component.onDestruction: graph.unregisterCard(nodeName, card)
            onXChanged: graph.repaintArrows()
            onYChanged: graph.repaintArrows()

            color: card.connectable ? "#ffffff" : "#f0f0f5"
            border.width: (nodeName === graph.selected || card.invalid) ? 2 : 1
            border.color: (graph.linkTarget === card.nodeName) ? "#fb8c00"
                          : card.invalid ? "#d32f2f"
                          : (nodeName === graph.selected ? "#1e88e5" : "#ccc")

            ToolTip.visible: clickMA.containsMouse && card.invalid
            ToolTip.text: "Missing required: " + card.missing.join(", ")

            MouseArea {
                id: clickMA
                anchors.fill: parent
                hoverEnabled: true
                onClicked: graph.nodeActivated(card.nodeName)
            }

            RowLayout {
                anchors.fill: parent
                anchors.margins: 8
                anchors.rightMargin: card.connectable ? 20 : 8
                spacing: 6

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1
                    Label {
                        text: card.nodeName
                        font.bold: true
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    Label {
                        text: card.typeName + (card.connectable ? "" : "  · device")
                        font.pixelSize: 10
                        color: "#888"
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                }

                Rectangle {
                    visible: card.connectable
                    Layout.alignment: Qt.AlignVCenter
                    implicitWidth: Math.max(20, countLabel.implicitWidth + 8)
                    implicitHeight: 20
                    radius: 10
                    color: card.conns > 0 ? "#1e88e5" : "#cfcfcf"
                    Label {
                        id: countLabel
                        anchors.centerIn: parent
                        text: card.conns
                        color: "white"
                        font.pixelSize: 11
                        font.bold: true
                    }
                }

                Button {
                    objectName: "del_" + card.nodeName
                    text: "✕"
                    implicitWidth: 24
                    implicitHeight: 24
                    padding: 0
                    onClicked: graph.removeNode(card.nodeName)
                }
            }

            Rectangle {
                id: nub
                visible: card.connectable
                objectName: "nub_" + card.nodeName
                width: 14; height: 14; radius: 7
                color: nubMouse.pressed || graph.linkFrom === card.nodeName ? "#fb8c00" : "#1e88e5"
                border.color: "white"
                border.width: 2
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                anchors.rightMargin: 3

                MouseArea {
                    id: nubMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    preventStealing: true
                    cursorShape: Qt.CrossCursor
                    onPressed: function (mouse) {
                        var p = mapToItem(graph, mouse.x, mouse.y)
                        graph.nubPressed(card.nodeName, nub)
                        graph.nubMoved(p.x, p.y)
                        mouse.accepted = true
                    }
                    onPositionChanged: function (mouse) {
                        if (!pressed) return
                        var p = mapToItem(graph, mouse.x, mouse.y)
                        graph.nubMoved(p.x, p.y)
                    }
                    onReleased: function (mouse) {
                        var p = mapToItem(graph, mouse.x, mouse.y)
                        graph.nubReleased(p.x, p.y)
                    }
                    onCanceled: graph.cancelLink()
                }
            }
        }
    }

    Popup {
        id: dirPopup
        modal: true
        focus: true
        padding: 12
        width: 320
        x: (graph.width - width) / 2
        y: 40
        closePolicy: Popup.CloseOnEscape

        property string fromName: ""
        property string toName: ""

        function begin(from, to) {
            fromName = from; toName = to
            keyField.text = ""; kindBox.currentIndex = 0
            open()
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 8

            Label {
                Layout.fillWidth: true
                elide: Text.ElideRight
                text: "Pipe  " + dirPopup.fromName + "  →  " + dirPopup.toName
                font.bold: true
            }
            RowLayout {
                Layout.fillWidth: true
                Label { text: "Directive"; Layout.preferredWidth: 70 }
                ComboBox {
                    id: kindBox
                    Layout.fillWidth: true
                    textRole: "label"
                    model: [
                        { kind: "pipe",   label: "plain pipe" },
                        { kind: "wrap",   label: "wrap(key)" },
                        { kind: "unwrap", label: "unwrap(key)" },
                        { kind: "on",     label: "on(field)" }
                    ]
                }
            }
            RowLayout {
                Layout.fillWidth: true
                visible: kindBox.currentIndex > 0
                Label {
                    text: kindBox.currentIndex === 3 ? "Field" : "Key"
                    Layout.preferredWidth: 70
                }
                TextField {
                    id: keyField
                    Layout.fillWidth: true
                    placeholderText: kindBox.currentIndex === 3 ? "field" : "a:b:[2]"
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                Button { objectName: "pipe_cancel"; text: "Cancel"; onClicked: dirPopup.close() }
                Button {
                    objectName: "pipe_connect"
                    text: "Connect"
                    enabled: kindBox.currentIndex === 0 || keyField.text.trim().length > 0
                    onClicked: {
                        var d = kindBox.model[kindBox.currentIndex]
                        if (graph.context.addPipe(dirPopup.fromName, dirPopup.toName,
                                                  d.kind, keyField.text) !== false) {
                            radapter.note("graph:pipe_connected|" + dirPopup.fromName + "|"
                                          + dirPopup.toName + "|" + d.kind
                                          + (keyField.text ? ":" + keyField.text : ""))
                        }
                        dirPopup.close()
                    }
                }
            }
        }
    }
}
