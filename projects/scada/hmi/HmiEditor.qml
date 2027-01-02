import QtQuick 2.13
import QtQuick.Window 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3
import "../qml"
import "../../_lib/ui"

Item {
    id: editor
    objectName: "hmiEditor"
    focus: true

    property var context: null
    property var liveValues: undefined
    property var liveQuality: undefined
    property bool live: false

    readonly property var candidateTags: context ? context.candidateTags() : []

    readonly property var viz: radapter.model.viz_json
        ? JSON.parse(radapter.model.viz_json)
        : ({ root: { id: "root", type: "Column", spacing: 8, children: [] }, connections: [] })
    readonly property bool canUndo: radapter.model.can_undo === true
    readonly property bool canRedo: radapter.model.can_redo === true
    readonly property string stateText: JSON.stringify({ viz: viz, can_undo: canUndo, can_redo: canRedo })
    readonly property string layoutText: {
        var out = {}
        for (var id in rects) {
            var r = rects[id]
            var p = canvasRoot.mapToItem(null, r.x, r.y)
            out[id] = { x: p.x, y: p.y, w: r.w, h: r.h, type: r.type }
        }
        return JSON.stringify(out)
    }
    readonly property var connections: viz && viz.connections ? viz.connections : []

    property string selectedId: "root"
    property string selectedConn: ""
    readonly property bool selectedIsContainer: {
        var f = findNode(selectedId)
        return !!f && isContainerType(f.node.type)
    }
    property var rects: ({})
    property var fields: []
    property var drag: null
    property var rubber: null

    readonly property var containerTypes: ["Row", "Column", "Grid", "Flow"]
    readonly property var widgetTypes: ["Gauge", "InfoDisplay", "Chart", "Spacer", "Custom"]
    readonly property var treeModel: radapter.model.rows("viz_rows", "id")

    function cmd(o) { radapter.model.send({ hmi: o }) }

    function clone(o) { return JSON.parse(JSON.stringify(o)) }

    onVizChanged: fields = fieldsFor(selectedId)

    function findNode(id, node, parent, index) {
        node = node || (viz && viz.root)
        if (!node) return null
        if (node.id === id) return { node: node, parent: parent || null, index: index === undefined ? -1 : index }
        if (node.children) {
            for (var i = 0; i < node.children.length; i++) {
                var found = findNode(id, node.children[i], node, i)
                if (found) return found
            }
        }
        return null
    }

    function nodeAt(id) { var f = findNode(id); return f ? f.node : null }

    function depthOf(id) {
        var d = 0, f = findNode(id)
        while (f && f.parent) { d++; f = findNode(f.parent.id) }
        return d
    }

    function isContainerType(type) { return containerTypes.indexOf(type) >= 0 }

    function select(id) {
        selectedId = id
        selectedConn = ""
        fields = fieldsFor(id)
        radapter.note("hmi:node_selected|" + (nodeAt(id) ? nodeAt(id).type : "?") + "|" + id)
    }

    function selectConnection(id) {
        selectedConn = id
        fields = connFieldsFor(id)
        radapter.note("hmi:connection_selected|" + id)
    }

    function deselect() {
        selectedId = ""
        selectedConn = ""
        fields = []
        radapter.note("hmi:node_deselected")
    }

    function fieldsFor(id) {
        var node = nodeAt(id)
        if (!node) return []
        var f = []
        if (isContainerType(node.type)) {
            f.push({ key: "spacing", label: "Spacing", kind: "number" })
            if (node.type === "Grid") f.push({ key: "columns", label: "Columns", kind: "number" })
        } else if (node.type === "Spacer") {
            f.push({ key: "stretch", label: "Stretch", kind: "number" })
        } else if (node.type === "Custom") {
            f.push({ key: "source", label: "QML source", kind: "text" })
            f.push({ key: "tag", label: "Tag", kind: "tag" })
        } else {
            f.push({ key: "tag", label: "Tag", kind: "tag" })
            f.push({ key: "label", label: "Label", kind: "text" })
            f.push({ key: "units", label: "Units", kind: "text" })
            if (node.type === "Gauge") {
                f.push({ key: "min", label: "Min", kind: "number" })
                f.push({ key: "max", label: "Max", kind: "number" })
                f.push({ key: "color", label: "Arc color", kind: "text" })
            }
            if (node.type === "InfoDisplay") f.push({ key: "decimals", label: "Decimals", kind: "number" })
            if (node.type === "Chart") {
                f.push({ key: "timeFrame", label: "Time frame (s)", kind: "number" })
                f.push({ key: "yMin", label: "Y min", kind: "number" })
                f.push({ key: "yMax", label: "Y max", kind: "number" })
                f.push({ key: "color", label: "Line color", kind: "text" })
            }
        }
        f.push({ key: "fillWidth", label: "Fill width", kind: "bool" })
        f.push({ key: "fillHeight", label: "Fill height", kind: "bool" })
        f.push({ key: "stretch", label: "Stretch", kind: "number" })
        f.push({ key: "preferredWidth", label: "Pref. width", kind: "number" })
        f.push({ key: "preferredHeight", label: "Pref. height", kind: "number" })
        return f
    }

    function connFieldsFor(id) {
        var c = null
        for (var i = 0; i < connections.length; i++) if (connections[i].id === id) c = connections[i]
        if (!c) return []
        return [
            { key: "kind", label: "Kind", kind: "text", conn: true },
            { key: "color", label: "Color", kind: "text", conn: true },
            { key: "width", label: "Width", kind: "number", conn: true },
            { key: "dash", label: "Dashed", kind: "bool", conn: true },
            { key: "arrow", label: "Arrow", kind: "bool", conn: true },
            { key: "tag", label: "Flow tag", kind: "tag", conn: true }
        ]
    }

    function selectedRect() { return selectedId ? rects[selectedId] : null }

    function selectedParentInfo() {
        var f = findNode(selectedId)
        return f ? f : null
    }

    function addChildToSelected(type) {
        editor.forceActiveFocus()
        var target = selectedId
        var f = findNode(selectedId)
        if (!f || !isContainerType(f.node.type)) {
            target = f && f.parent ? f.parent.id : "root"
        }
        cmd({ op: "add", type: type, parent: target })
        radapter.note("hmi:node_added|" + type)
    }

    function geometryOf(id) { return rects[id] || null }

    function onNodeGeometry(id, x, y, w, h, type) {
        var next = {}
        for (var k in rects) next[k] = rects[k]
        next[id] = { x: x, y: y, w: w, h: h, type: type }
        rects = next
    }

    function nodeAtPoint(x, y) {
        var best = null
        for (var id in rects) {
            var r = rects[id]
            if (x < r.x || y < r.y || x > r.x + r.w || y > r.y + r.h) continue
            if (!best || r.w * r.h < best.rect.w * best.rect.h) best = { id: id, rect: r }
        }
        return best
    }

    function dropTargetInfo() { return drag && drag.target ? drag.target : null }
    function dropRect() {
        var t = dropTargetInfo()
        return t && t.rect ? t.rect : { x: 0, y: 0, w: 0, h: 0 }
    }
    function dropField(name) {
        var t = dropTargetInfo()
        return t ? (t[name] === undefined ? "" : t[name]) : ""
    }
    function dropBand() {
        var t = dropTargetInfo()
        return t && t.band ? t.band : null
    }
    function dropWrap() {
        var t = dropTargetInfo()
        return t && t.wrap ? t.wrap : ""
    }
    function dropSlot() {
        var z = dropField("zone")
        return z === "before" || z === "after"
    }
    function slotLine() {
        var r = dropRect()
        if (dropField("horizontal"))
            return { x: dropField("zone") === "before" ? r.x - 2 : r.x + r.w - 2, y: r.y, w: 4, h: r.h }
        return { x: r.x, y: dropField("zone") === "before" ? r.y - 2 : r.y + r.h - 2, w: r.w, h: 4 }
    }
    function slotBand() {
        var r = dropRect()
        var d = 22
        if (dropField("horizontal"))
            return { x: dropField("zone") === "before" ? r.x - d : r.x + r.w, y: r.y, w: d, h: r.h }
        return { x: r.x, y: dropField("zone") === "before" ? r.y - d : r.y + r.h, w: r.w, h: d }
    }

    function slotIndex(containerId, x, y) {
        var node = nodeAt(containerId)
        if (!node || !node.children) return 1
        var horizontal = node.type === "Row" || node.type === "Flow"
        var count = 0
        for (var i = 0; i < node.children.length; i++) {
            var r = rects[node.children[i].id]
            if (!r) continue
            var mid = horizontal ? r.x + r.w / 2 : r.y + r.h / 2
            if ((horizontal ? x : y) > mid) count = i + 1
        }
        return count + 1
    }

    function newBand(containerId, idx, stacked) {
        var a = rects[containerId]
        var node = nodeAt(containerId)
        var kids = (node && node.children) || []
        var size = 34
        var prev = idx > 1 ? rects[kids[idx - 2] ? kids[idx - 2].id : ""] : null
        var first = kids.length > 0 ? rects[kids[0].id] : null
        if (stacked) {
            var y = a.y
            if (prev) y = prev.y + prev.h
            else if (first) y = first.y - size
            return { x: a.x, y: Math.max(0, y), w: a.w, h: size }
        }
        var x = a.x
        if (prev) x = prev.x + prev.w
        else if (first) x = first.x - size
        return { x: Math.max(0, x), y: a.y, w: size, h: a.h }
    }

    function edgeZone(containerId, x, y) {
        var ar = rects[containerId]
        var node = nodeAt(containerId)
        if (!ar || !node || !isContainerType(node.type)) return null
        var stacked = node.type !== "Row" && node.type !== "Flow"
        var edge = 26
        var nearX = x - ar.x < edge || (ar.x + ar.w) - x < edge
        var nearY = y - ar.y < edge || (ar.y + ar.h) - y < edge
        if (stacked && nearX && ar.w > edge * 3) {
            var rowIdx = slotIndex(containerId, x, y)
            return { id: containerId, parent: containerId, index: rowIdx, zone: "newRow", wrap: "Row",
                     type: node.type, rect: ar, horizontal: false,
                     band: newBand(containerId, rowIdx, true) }
        }
        if (!stacked && nearY && ar.h > edge * 3) {
            var colIdx = slotIndex(containerId, x, y)
            return { id: containerId, parent: containerId, index: colIdx, zone: "newColumn",
                     wrap: "Column", type: node.type, rect: ar, horizontal: true,
                     band: newBand(containerId, colIdx, false) }
        }
        return null
    }

    function dropTarget(x, y) {
        var hit = nodeAtPoint(x, y)
        var probe = hit ? hit.id : "root"
        while (probe) {
            var zone = edgeZone(probe, x, y)
            if (zone) return zone
            if (probe === "root") break
            var up = findNode(probe)
            probe = up && up.parent ? up.parent.id : ""
        }
        if (!hit) {
            var rootRect = rects["root"] || { x: 0, y: 0, w: 0, h: 0 }
            return { id: "root", parent: "root", index: 0, zone: "into", type: "Column", rect: rootRect }
        }
        var r = hit.rect
        var container = isContainerType(r.type)
        var fx = (x - r.x) / Math.max(1, r.w)
        var fy = (y - r.y) / Math.max(1, r.h)
        if (container && fx > 0.22 && fx < 0.78 && fy > 0.22 && fy < 0.78) {
            var n = nodeAt(hit.id)
            return { id: hit.id, parent: hit.id, index: n && n.children ? n.children.length : 0, zone: "into", type: r.type, rect: r }
        }
        var f = findNode(hit.id)
        if (!f || !f.parent) {
            var root = nodeAt("root")
            return { id: "root", parent: "root", index: root && root.children ? root.children.length : 0, zone: "into", type: "Column", rect: r }
        }
        var parentNode = f.parent
        var horizontal = parentNode.type === "Row" || parentNode.type === "Flow"
        var before = horizontal ? fx < 0.5 : fy < 0.5
        return {
            id: hit.id, parent: parentNode.id,
            index: before ? f.index : f.index + 1,
            zone: before ? "before" : "after", type: r.type, rect: r, horizontal: horizontal
        }
    }

    function portDots() {
        var out = []
        var names = pipes.ports
        for (var id in rects) {
            if (isContainerType(rects[id].type)) continue
            for (var i = 0; i < names.length; i++) {
                var p = pipes.portPoint(id, names[i])
                if (p) out.push({ id: id, port: names[i], x: p.x, y: p.y })
            }
        }
        return out
    }

    function pasteTarget() {
        var f = findNode(selectedId)
        if (f && isContainerType(f.node.type)) return f.node.id
        return f && f.parent ? f.parent.id : "root"
    }

    function canvasPoint(x, y) {
        var p = canvasRoot.mapFromItem(editor, x, y)
        return { x: p.x, y: p.y }
    }

    function beginDrag(kind, payload, x, y) {
        var p = canvasPoint(x, y)
        drag = { kind: kind, id: payload.id || "", type: payload.type || "", x: x, y: y,
                 target: dropTarget(p.x, p.y), label: payload.label || payload.type || "" }
    }

    function dragTo(x, y) {
        if (!drag) return
        var p = canvasPoint(x, y)
        drag = { kind: drag.kind, id: drag.id, type: drag.type, label: drag.label,
                 x: x, y: y, target: dropTarget(p.x, p.y) }
    }

    function endDrag(x, y) {
        if (!drag) return
        var p = canvasPoint(x, y)
        var t = dropTarget(p.x, p.y)
        var wrap = t && t.wrap ? t.wrap : undefined
        var index = t && t.zone !== "into" ? t.index : undefined
        if (drag.kind === "add") {
            if (t) cmd({ op: "add", type: drag.type, parent: t.parent, index: index, wrap: wrap })
            radapter.note("hmi:node_added|" + drag.type)
        } else if (drag.kind === "move") {
            if (t && drag.id !== t.parent) {
                cmd({ op: "move", id: drag.id, parent: t.parent, index: index, wrap: wrap })
                radapter.note("hmi:node_dropped|" + t.id + "|" + t.zone)
            }
        }
        drag = null
    }

    function beginPortDrag(fromId, port, x, y) {
        rubber = { from: fromId, port: port, x: x, y: y, to: "" }
    }

    function portDragTo(x, y) {
        if (!rubber) return
        rubber.x = x
        rubber.y = y
        var hit = nodeAtPoint(x, y)
        rubber.to = hit && hit.id !== rubber.from ? hit.id : ""
        rubber = clone(rubber)
    }

    function endPortDrag(x, y) {
        if (!rubber) return
        var hit = nodeAtPoint(x, y)
        if (hit && hit.id !== rubber.from) {
            var toPort = nearestPort(hit.rect, x, y)
            cmd({ op: "connect", from: rubber.from, from_port: rubber.port, to: hit.id, to_port: toPort })
            radapter.note("hmi:connection_added|" + rubber.from + "|" + hit.id)
        }
        rubber = null
    }

    function nearestPort(rect, x, y) {
        var d = { left: Math.abs(x - rect.x), right: Math.abs(x - (rect.x + rect.w)),
                  top: Math.abs(y - rect.y), bottom: Math.abs(y - (rect.y + rect.h)) }
        var best = "left", bestD = d.left
        for (var k in d) if (d[k] < bestD) { best = k; bestD = d[k] }
        return best
    }

    Keys.onPressed: function (event) {
        if (event.matches(StandardKey.Undo) || (event.key === Qt.Key_Z && (event.modifiers & Qt.ControlModifier) && !(event.modifiers & Qt.ShiftModifier))) {
            cmd({ op: "undo" }); event.accepted = true
        } else if ((event.key === Qt.Key_Z && (event.modifiers & Qt.ControlModifier) && (event.modifiers & Qt.ShiftModifier)) || event.matches(StandardKey.Redo)) {
            cmd({ op: "redo" }); event.accepted = true
        } else if (event.key === Qt.Key_D && (event.modifiers & Qt.ControlModifier)) {
            if (selectedId && selectedId !== "root") cmd({ op: "duplicate", id: selectedId }); event.accepted = true
        } else if (event.key === Qt.Key_C && (event.modifiers & Qt.ControlModifier)) {
            if (selectedId && selectedId !== "root") cmd({ op: "copy", id: selectedId }); event.accepted = true
        } else if (event.key === Qt.Key_X && (event.modifiers & Qt.ControlModifier)) {
            if (selectedId && selectedId !== "root") cmd({ op: "cut", id: selectedId }); event.accepted = true
        } else if (event.key === Qt.Key_V && (event.modifiers & Qt.ControlModifier)) {
            cmd({ op: "paste", parent: pasteTarget() }); event.accepted = true
        } else if (event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace) {
            if (selectedConn) cmd({ op: "disconnect", id: selectedConn })
            else if (selectedId && selectedId !== "root") cmd({ op: "remove", id: selectedId })
            event.accepted = true
        } else if (event.key === Qt.Key_Escape) {
            deselect(); event.accepted = true
        } else if (event.key === Qt.Key_Tab) {
            var ids = []; for (var k in rects) ids.push(k)
            if (ids.length) {
                var i = ids.indexOf(selectedId)
                select(ids[(i + 1) % ids.length])
            }
            event.accepted = true
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        ToolBar {
            Layout.fillWidth: true
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 6

                Label { text: "Layouts"; font.bold: true }
                Repeater { model: editor.containerTypes; delegate: palButton }
                ToolSeparator {}
                Label { text: "Widgets"; font.bold: true }
                Repeater { model: editor.widgetTypes; delegate: palButton }

                Component {
                    id: palButton
                    Rectangle {
                        objectName: "pal_" + label
                        readonly property string label: modelData
                        readonly property bool widget: editor.widgetTypes.indexOf(label) >= 0
                        width: widget ? 74 : 54
                        height: 26
                        radius: 4
                        color: palMouse.containsMouse ? (widget ? "#c8e6c9" : "#bbdefb")
                                                      : (widget ? "#e8f5e9" : "#e3f2fd")
                        border.color: widget ? "#a5d6a7" : "#90caf9"
                        Text { anchors.centerIn: parent; text: parent.label; font.pixelSize: 11 }
                        MouseArea {
                            id: palMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            preventStealing: true
                            property real px: 0
                            property real py: 0
                            property bool moved: false
                            onPressed: function (mouse) { px = mouse.x; py = mouse.y; moved = false }
                            onPositionChanged: function (mouse) {
                                if (!pressed) return
                                if (!moved && Math.abs(mouse.x - px) + Math.abs(mouse.y - py) < 6) return
                                if (!moved) {
                                    moved = true
                                    var start = mapToItem(editor, px, py)
                                    editor.beginDrag("add", { type: label, label: label }, start.x, start.y)
                                }
                                var p = mapToItem(editor, mouse.x, mouse.y)
                                editor.dragTo(p.x, p.y)
                            }
                            onReleased: function (mouse) {
                                var p = mapToItem(editor, mouse.x, mouse.y)
                                if (moved) editor.endDrag(p.x, p.y)
                                else editor.addChildToSelected(label)
                            }
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                Rectangle {
                    width: 8; height: 8; radius: 4
                    color: editor.canUndo ? "#fb8c00" : "transparent"
                    ToolTip.visible: tipHover.hovered
                    ToolTip.text: "modified"
                    HoverHandler { id: tipHover }
                }
                Button { text: "↶"; enabled: editor.canUndo; onClicked: editor.cmd({ op: "undo" }) }
                Button { text: "↷"; enabled: editor.canRedo; onClicked: editor.cmd({ op: "redo" }) }
                Row {
                    visible: editor.live
                    spacing: 4
                    Rectangle { width: 10; height: 10; radius: 5; color: "#43a047"; anchors.verticalCenter: parent.verticalCenter }
                    Label { text: "LIVE"; color: "#43a047"; font.bold: true; anchors.verticalCenter: parent.verticalCenter }
                }
            }
        }

        DockHost {
            id: hmiDock
            Layout.fillWidth: true
            Layout.fillHeight: true
            appWindow: Window.window
            centerContent: hmiCenter

            SplitView {
                id: hmiCenter
                anchors.fill: parent ? parent : undefined
                orientation: Qt.Horizontal

                ColumnLayout {
                    SplitView.preferredWidth: 200
                    SplitView.minimumWidth: 150
                    Label { text: "Structure"; font.bold: true; padding: 6 }
                    ListView {
                        id: treeList
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        focus: true
                        model: editor.treeModel
                        delegate: Rectangle {
                            id: rowItem
                            objectName: "tree_" + model.id
                            width: treeList.width
                            height: 24
                            color: model.id === editor.selectedId ? "#e3f2fd" : "transparent"
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                x: 8 + model.depth * 14
                                width: parent.width - x - 4
                                text: model.label
                                elide: Text.ElideRight
                                color: model.id === editor.selectedId ? "#1565c0" : "#333"
                            }
                            MouseArea {
                                anchors.fill: parent
                                preventStealing: true
                                property real px: 0
                                property real py: 0
                                property bool moved: false
                                onPressed: function (mouse) { px = mouse.x; py = mouse.y; moved = false }
                                onPositionChanged: function (mouse) {
                                    if (!pressed) return
                                    if (!moved && Math.abs(mouse.x - px) + Math.abs(mouse.y - py) < 6) return
                                    if (!moved) {
                                        moved = true
                                        editor.select(model.id)
                                        var start = mapToItem(editor, px, py)
                                        editor.beginDrag("move", { id: model.id, label: model.label },
                                                         start.x, start.y)
                                    }
                                    var p = mapToItem(editor, mouse.x, mouse.y)
                                    editor.dragTo(p.x, p.y)
                                }
                                onReleased: function (mouse) {
                                    var p = mapToItem(editor, mouse.x, mouse.y)
                                    if (moved) editor.endDrag(p.x, p.y)
                                    else { editor.select(model.id); treeList.forceActiveFocus() }
                                }
                            }
                        }
                    }
                }

                ColumnLayout {
                    SplitView.fillWidth: true
                    SplitView.minimumWidth: 260
                    Label { text: "Canvas"; font.bold: true; padding: 6 }
                    Frame {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Flickable {
                            id: canvasFlick
                            anchors.fill: parent
                            contentWidth: Math.max(width, canvasRoot.width)
                            contentHeight: Math.max(height, canvasRoot.height)
                            clip: true
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                            ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

                            Item {
                                id: canvasRoot
                                width: Math.max(canvasFlick.width, 0)
                                height: Math.max(canvasFlick.height, canvasLayout.implicitHeight + 40)

                                Node {
                                    id: canvasLayout
                                    x: 20
                                    y: 20
                                    width: parent.width - 40
                                    height: parent.height - 40
                                    spec: editor.viz ? editor.viz.root : ({})
                                    mode: "design"
                                    selectedId: editor.selectedId
                                    canvasItem: canvasRoot
                                    liveValues: editor.liveValues
                                    liveQuality: editor.liveQuality
                                    onSelectRequested: editor.select(id)
                                    onGeometry: function (id, x, y, w, h, type) {
                                        editor.onNodeGeometry(id, x, y, w, h, type)
                                    }
                                }

                                PipeLayer {
                                    id: pipes
                                    anchors.fill: parent
                                    rects: editor.rects
                                    connections: editor.connections
                                    selectedConn: editor.selectedConn
                                    design: true
                                    onSelectRequested: editor.selectConnection(connId)
                                }

                                MouseArea {
                                    id: canvasMouse
                                    anchors.fill: parent
                                    enabled: editor.drag === null && editor.rubber === null
                                    onClicked: function (mouse) {
                                        var hitConn = pipes.hitConn(mouse.x, mouse.y)
                                        if (hitConn.length) { editor.selectConnection(hitConn); return }
                                        var hit = editor.nodeAtPoint(mouse.x, mouse.y)
                                        if (hit) editor.select(hit.id)
                                        else editor.deselect()
                                    }
                                }

                                Repeater {
                                    model: editor.portDots()
                                    delegate: Rectangle {
                                        objectName: "port_" + modelData.id + "_" + modelData.port
                                        x: modelData.x - 6
                                        y: modelData.y - 6
                                        width: 12
                                        height: 12
                                        radius: 6
                                        color: "#ffffff"
                                        border.color: "#1565c0"
                                        border.width: 2
                                        opacity: modelData.id === editor.selectedId || dotMouse.containsMouse
                                                 || (editor.rubber !== null && editor.rubber.from === modelData.id) ? 1 : 0.5
                                        MouseArea {
                                            id: dotMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            preventStealing: true
                                            cursorShape: Qt.CrossCursor
                                            onPressed: function (mouse) {
                                                var p = mapToItem(canvasRoot, mouse.x, mouse.y)
                                                editor.beginPortDrag(modelData.id, modelData.port, p.x, p.y)
                                                mouse.accepted = true
                                            }
                                            onPositionChanged: function (mouse) {
                                                var p = mapToItem(canvasRoot, mouse.x, mouse.y)
                                                editor.portDragTo(p.x, p.y)
                                            }
                                            onReleased: function (mouse) {
                                                var p = mapToItem(canvasRoot, mouse.x, mouse.y)
                                                editor.endPortDrag(p.x, p.y)
                                            }
                                        }
                                    }
                                }

                                Rectangle {
                                    visible: editor.rubber !== null
                                    x: editor.rubber ? Math.min(editor.rubber.x, pipes.portPoint(editor.rubber.from, editor.rubber.port).x) : 0
                                    y: editor.rubber ? pipes.portPoint(editor.rubber.from, editor.rubber.port).y : 0
                                    width: editor.rubber ? Math.abs(editor.rubber.x - pipes.portPoint(editor.rubber.from, editor.rubber.port).x) : 0
                                    height: 2
                                    color: "#1565c0"
                                }

                                Rectangle {
                                    visible: editor.rubber !== null
                                    x: editor.rubber ? editor.rubber.x : 0
                                    y: editor.rubber ? Math.min(editor.rubber.y, pipes.portPoint(editor.rubber.from, editor.rubber.port).y) : 0
                                    width: 2
                                    height: editor.rubber ? Math.abs(editor.rubber.y - pipes.portPoint(editor.rubber.from, editor.rubber.port).y) : 0
                                    color: "#1565c0"
                                }

                                Rectangle {
                                    visible: editor.dropField("zone") === "into"
                                    x: editor.dropRect().x
                                    y: editor.dropRect().y
                                    width: editor.dropRect().w
                                    height: editor.dropRect().h
                                    color: "#221565c0"
                                    border.color: "#1565c0"
                                    border.width: 2
                                    radius: 3
                                }

                                Rectangle {
                                    visible: editor.dropSlot()
                                    x: editor.slotBand().x
                                    y: editor.slotBand().y
                                    width: editor.slotBand().w
                                    height: editor.slotBand().h
                                    color: "#331565c0"
                                }

                                Rectangle {
                                    visible: editor.dropSlot()
                                    x: editor.slotLine().x
                                    y: editor.slotLine().y
                                    width: editor.slotLine().w
                                    height: editor.slotLine().h
                                    color: "#1565c0"
                                    radius: 2
                                }

                                Rectangle {
                                    visible: editor.dropBand() !== null
                                    x: editor.dropBand() ? editor.dropBand().x : 0
                                    y: editor.dropBand() ? editor.dropBand().y : 0
                                    width: editor.dropBand() ? editor.dropBand().w : 0
                                    height: editor.dropBand() ? editor.dropBand().h : 0
                                    color: "#221565c0"
                                    border.color: "#1565c0"
                                    border.width: 2
                                    radius: 3

                                    Text {
                                        anchors.centerIn: parent
                                        text: "new " + editor.dropWrap()
                                        color: "#1565c0"
                                        font.bold: true
                                        font.pixelSize: 12
                                    }
                                }
                            }
                        }
                    }
                }

            }

            DockablePanel {
                id: hmiProps
                side: "right"; homeSide: "right"
                    title: editor.selectedConn.length ? ("Connection — " + editor.selectedConn)
                         : !editor.selectedId ? "Properties"
                         : editor.selectedId === "root" ? "Properties — Root"
                         : ("Properties — " + (editor.nodeAt(editor.selectedId)
                                               ? editor.nodeAt(editor.selectedId).type : ""))

                    ColumnLayout {
                        anchors.fill: parent ? parent : undefined
                        ScrollView {
                            id: propScroll
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.margins: 8
                            clip: true
                            ColumnLayout {
                                width: propScroll.availableWidth
                                spacing: 8

                                Repeater {
                                    model: editor.fields
                                    delegate: ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 2
                                        property var field: modelData
                                        property var node: editor.selectedId ? editor.nodeAt(editor.selectedId) : ({})
                                        property var conn: editor.connById(editor.selectedConn)
                                        property var target: field.conn ? conn : node

                                        Label { text: field.label; font.pixelSize: 11; color: "#666" }

                                        Loader {
                                            Layout.fillWidth: true
                                            active: field.kind === "text"
                                            sourceComponent: TextField {
                                                property string boundValue: target && target[field.key] !== undefined ? String(target[field.key]) : ""
                                                text: boundValue
                                                onBoundValueChanged: if (!activeFocus) text = boundValue
                                                onEditingFinished: editor.setField(field, text)
                                            }
                                        }
                                        Loader {
                                            Layout.fillWidth: true
                                            active: field.kind === "number"
                                            sourceComponent: TextField {
                                                property string boundValue: target && target[field.key] !== undefined ? String(target[field.key]) : ""
                                                text: boundValue
                                                onBoundValueChanged: if (!activeFocus) text = boundValue
                                                inputMethodHints: Qt.ImhFormattedNumbersOnly
                                                validator: DoubleValidator {}
                                                onEditingFinished: editor.setField(field, text === "" ? "" : Number(text))
                                            }
                                        }
                                        Loader {
                                            active: field.kind === "bool"
                                            sourceComponent: CheckBox {
                                                property bool boundValue: target && target[field.key] === true
                                                checked: boundValue
                                                onBoundValueChanged: if (!pressed) checked = boundValue
                                                onToggled: editor.setField(field, checked ? true : "")
                                            }
                                        }
                                        Loader {
                                            Layout.fillWidth: true
                                            active: field.kind === "tag"
                                            sourceComponent: ComboBox {
                                                editable: true
                                                model: editor.candidateTags
                                                property string boundValue: target && target[field.key] !== undefined ? String(target[field.key]) : ""
                                                onBoundValueChanged: if (!activeFocus) editText = boundValue
                                                Component.onCompleted: editText = boundValue
                                                onAccepted: editor.setField(field, editText)
                                                onActivated: if (currentIndex >= 0) editor.setField(field, currentText)
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

    function connById(id) {
        for (var i = 0; i < connections.length; i++) if (connections[i].id === id) return connections[i]
        return null
    }

    function setField(field, value) {
        if (field.conn) {
            if (selectedConn) cmd({ op: "conn_prop", id: selectedConn, key: field.key, value: value })
        } else if (selectedId) {
            cmd({ op: "prop", id: selectedId, key: field.key, value: value })
        }
        radapter.note("hmi:prop_changed|" + field.key)
    }

    Rectangle {
        visible: editor.drag !== null
        z: 1000
        x: editor.drag ? editor.drag.x + 12 : 0
        y: editor.drag ? editor.drag.y + 12 : 0
        width: ghostText.implicitWidth + 16
        height: 24
        radius: 4
        color: "#e3f2fd"
        border.color: "#2196f3"
        Text {
            id: ghostText
            anchors.centerIn: parent
            text: editor.drag && editor.drag.label ? editor.drag.label : ""
            font.bold: true
        }
    }

    Rectangle {
        id: floatingBar
        visible: editor.selectedId.length > 0 && editor.selectedId !== "root"
                 && editor.drag === null && editor.rubber === null
        z: 900
        property var r: editor.selectedRect()
        property var at: r ? canvasRoot.mapToItem(editor, r.x, r.y) : ({ x: 0, y: 0 })
        x: r ? Math.max(4, Math.min(editor.width - width - 4, at.x)) : 0
        y: r ? Math.max(4, at.y - 34) : 0
        width: barRow.implicitWidth + 8
        height: 28
        radius: 4
        color: "#f5f5f5"
        border.color: "#ddd"
        Row {
            id: barRow
            anchors.centerIn: parent
            spacing: 4
            Button { objectName: "act_duplicate"; text: "⧉"; implicitWidth: 24; implicitHeight: 22
                     ToolTip.visible: hovered; ToolTip.text: "Duplicate (Ctrl+D)"
                     onClicked: editor.cmd({ op: "duplicate", id: editor.selectedId }) }
            Button { objectName: "act_delete"; text: "✕"; implicitWidth: 24; implicitHeight: 22
                     ToolTip.visible: hovered; ToolTip.text: "Delete"
                     onClicked: editor.cmd({ op: "remove", id: editor.selectedId }) }
            Button { objectName: "act_wrap_row"; text: "↔"; implicitWidth: 24; implicitHeight: 22
                     ToolTip.visible: hovered; ToolTip.text: "Wrap in a Row"
                     onClicked: editor.cmd({ op: "wrap", id: editor.selectedId, type: "Row" }) }
            Button { objectName: "act_wrap_column"; text: "↕"; implicitWidth: 24; implicitHeight: 22
                     ToolTip.visible: hovered; ToolTip.text: "Wrap in a Column"
                     onClicked: editor.cmd({ op: "wrap", id: editor.selectedId, type: "Column" }) }
            Button { objectName: "act_spacer"; text: "▭"; implicitWidth: 24; implicitHeight: 22
                     visible: editor.selectedIsContainer
                     ToolTip.visible: hovered; ToolTip.text: "Add a spacer"
                     onClicked: editor.cmd({ op: "add", type: "Spacer", parent: editor.selectedId }) }
        }
    }
}
