import QtQuick 2.13
import QtQuick.Window 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3

Item {
    id: host
    property var appWindow: null
    property Item centerContent: null
    property var panels: []
    property string dropZone: ""
    property int dropIndex: 0
    property var draggingPanel: null
    property real ghostX: 0
    property real ghostY: 0
    readonly property int headerH: 28

    Component.onCompleted: {
        var ps = []
        for (var i = 0; i < children.length; i++)
            if (children[i].isDockPanel) ps.push(children[i])
        panels = ps
        for (var j = 0; j < ps.length; j++) ps[j].host = host
        if (centerContent) { centerContent.parent = centerSlot; centerContent.anchors.fill = centerSlot }
        relayout()
    }

    function panelsOn(side) {
        var r = []
        for (var i = 0; i < panels.length; i++) if (panels[i].side === side) r.push(panels[i])
        return r
    }
    function slotFor(side) {
        return side === "left" ? leftSlot : side === "right" ? rightSlot : bottomSlot
    }

    property bool bottomCollapsed: false

    onBottomCollapsedChanged: {
        if (panelsOn("bottom").length === 0) return
        bottomSlot.visible = false
        Qt.callLater(function () { bottomSlot.visible = panelsOn("bottom").length > 0 })
    }

    function relayout() {
        bottomCollapsed = allMinimizedOn("bottom")
        layoutEdge("left");  layoutEdge("right");  layoutEdge("bottom")
        leftSlot.visible   = panelsOn("left").length > 0
        rightSlot.visible  = panelsOn("right").length > 0
        bottomSlot.visible = panelsOn("bottom").length > 0
    }
    function allMinimizedOn(side) {
        var l = panelsOn(side)
        if (l.length === 0) return false
        for (var i = 0; i < l.length; i++) if (!l[i].minimized) return false
        return true
    }
    function layoutEdge(side) {
        var slot = slotFor(side)
        var list = panelsOn(side)
        var horizontal = (side === "bottom")

        var nMin = 0
        for (var i = 0; i < list.length; i++) {
            var p = list[i]
            p.anchors.fill = undefined
            if (p.parent !== slot) p.parent = slot
            p.visible = true
            if (p.minimized) nMin++
        }
        var nExp = list.length - nMin
        if (horizontal) {

            var collapsedW = 130
            var x = 0
            if (nExp === 0) {
                var evenW = list.length > 0 ? slot.width / list.length : 0
                for (var a = 0; a < list.length; a++) {
                    var pa = list[a]
                    pa.x = x; pa.width = evenW; pa.y = 0; pa.height = slot.height
                    x += evenW
                }
            } else {
                var freeW = Math.max(0, slot.width - nMin * collapsedW)
                var eachW = Math.max(freeW / nExp, 150)
                for (var c = 0; c < list.length; c++) {
                    var pc = list[c]
                    pc.x = x; pc.y = 0; pc.height = slot.height
                    pc.width = pc.minimized ? collapsedW : eachW
                    x += pc.width
                }
            }
        } else {
            var freeH = Math.max(0, slot.height - nMin * headerH)
            var eachH = nExp > 0 ? Math.max(freeH / nExp, 100) : 0
            var y = 0
            for (var b = 0; b < list.length; b++) {
                var pb = list[b]
                pb.x = 0; pb.width = slot.width
                pb.y = y
                pb.height = pb.minimized ? headerH : eachH
                y += pb.height
            }
        }
    }

    function movePanel(panel, side, edgeIndex) {
        var arr = []
        for (var i = 0; i < panels.length; i++) if (panels[i] !== panel) arr.push(panels[i])
        panel.side = side
        var slots = []
        for (var j = 0; j < arr.length; j++) if (arr[j].side === side) slots.push(j)
        var at
        if (slots.length === 0)              at = arr.length
        else if (edgeIndex >= slots.length)  at = slots[slots.length - 1] + 1
        else                                 at = slots[Math.max(0, edgeIndex)]
        arr.splice(at, 0, panel)
        panels = arr
        relayout()
    }
    function dock(panel, side) { radapter.note("dock:docked|" + panel.title + "|" + side); movePanel(panel, side, 1e9); closeFloat(panel) }
    function closeFloat(panel) {
        if (panel._win) { var w = panel._win; panel._win = null; w.close() }
    }
    function floatPanel(panel) {
        radapter.note("dock:floated|" + panel.title)
        panel.side = "float"
        relayout()
        var win = floatComp.createObject(null, { panel: panel })
        panel._win = win
        if (appWindow) { win.x = appWindow.x + 140; win.y = appWindow.y + 120 }
        panel.parent = win.body
        panel.anchors.fill = win.body
        panel.visible = true
        win.show(); win.raise(); win.requestActivate()
    }

    function beginPanelDrag(panel) { draggingPanel = panel; dropZone = ""; dropIndex = 0 }
    function updatePanelDrag(gx, gy) {
        if (!draggingPanel) return
        var lp = mapFromGlobal(gx, gy)
        ghostX = lp.x; ghostY = lp.y
        dropZone = zoneForPoint(lp.x, lp.y)
        dropIndex = (dropZone === "left" || dropZone === "right" || dropZone === "bottom")
                    ? dropIndexFor(dropZone) : 0
    }
    function overSlot(slot, x, y) {
        if (!slot.visible) return false
        var p = slot.mapFromItem(host, x, y)
        return p.x >= 0 && p.y >= 0 && p.x <= slot.width && p.y <= slot.height
    }
    function zoneForPoint(x, y) {
        if (x < -50 || y < -50 || x > width + 50 || y > height + 50) return "out"

        if (overSlot(rightSlot, x, y))  return "right"
        if (overSlot(leftSlot, x, y))   return "left"
        if (overSlot(bottomSlot, x, y)) return "bottom"

        var band = 90
        if (y > height - band) return "bottom"
        if (x < band) return "left"
        if (x > width - band) return "right"
        return ""
    }

    function dropIndexFor(side) {
        var slot = slotFor(side)
        var lp = slot.mapFromItem(host, ghostX, ghostY)
        var list = []
        var on = panelsOn(side)
        for (var i = 0; i < on.length; i++) if (on[i] !== draggingPanel) list.push(on[i])
        var idx = list.length
        for (var j = 0; j < list.length; j++) {
            var p = list[j]
            var mid = (side === "bottom") ? (p.x + p.width / 2) : (p.y + p.height / 2)
            var c   = (side === "bottom") ? lp.x : lp.y
            if (c < mid) { idx = j; break }
        }
        return idx
    }
    function endPanelDrag() {
        var p = draggingPanel, z = dropZone, idx = dropIndex
        draggingPanel = null
        dropZone = ""
        if (!p) return
        if (z === "left" || z === "right" || z === "bottom") {
            movePanel(p, z, idx); closeFloat(p)
            radapter.note("dock:docked|" + p.title + "|" + z)
        }
        else if (z === "out" && p.side !== "float") floatPanel(p)

    }

    function updateDrag(win) {
        if (!win.tracking) return
        dropZone = zoneFor(win)
        snapTimer.restart()
    }
    function zoneFor(win) {
        var w = appWindow
        if (!w) return ""
        var band = 90
        var cx = win.x + win.width / 2, cy = win.y + win.height / 2
        if (cx < w.x - band || cx > w.x + w.width + band) return ""
        if (cy < w.y - band || cy > w.y + w.height + band) return ""
        if (win.y + win.height >= w.y + w.height - band) return "bottom"
        if (win.x <= w.x + band) return "left"
        if (win.x + win.width >= w.x + w.width - band) return "right"
        return ""
    }
    Timer {
        id: snapTimer
        interval: 350
        onTriggered: {
            if (host.dropZone === "" || host.dropZone === "out") return
            var fp = host.panelsOn("float")
            if (fp.length) host.dock(fp[0], host.dropZone)
        }
    }

    SplitView {
        id: vsplit
        anchors.fill: parent
        orientation: Qt.Vertical

        SplitView {
            id: hsplit
            orientation: Qt.Horizontal
            SplitView.fillHeight: true

            Item {
                id: leftSlot; visible: false
                SplitView.preferredWidth: 300; SplitView.minimumWidth: 170
                clip: true
                onWidthChanged: host.layoutEdge("left"); onHeightChanged: host.layoutEdge("left")
            }
            Item { id: centerSlot; SplitView.fillWidth: true; SplitView.minimumWidth: 220 }
            Item {
                id: rightSlot; visible: false
                SplitView.preferredWidth: 400; SplitView.minimumWidth: 220
                clip: true
                onWidthChanged: host.layoutEdge("right"); onHeightChanged: host.layoutEdge("right")
            }
        }
        Item {
            id: bottomSlot; visible: false
            clip: true
            SplitView.preferredHeight: host.bottomCollapsed ? host.headerH : 240
            SplitView.minimumHeight:   host.bottomCollapsed ? host.headerH : 110
            SplitView.maximumHeight:   host.bottomCollapsed ? host.headerH : 1000000
            onWidthChanged: host.layoutEdge("bottom"); onHeightChanged: host.layoutEdge("bottom")
        }
    }

    Rectangle {
        visible: host.dropZone === "left" || host.dropZone === "right" || host.dropZone === "bottom"
        z: 9998
        color: "#332196f3"
        border.color: "#2196f3"; border.width: 2
        x: host.dropZone === "right" ? (rightSlot.visible ? rightSlot.x : host.width - (leftSlot.visible ? leftSlot.width : 300))
                                    : 0
        y: host.dropZone === "bottom" ? (bottomSlot.visible ? bottomSlot.y : host.height - 240) : 0
        width: host.dropZone === "bottom" ? host.width
               : (host.dropZone === "right" ? (rightSlot.visible ? rightSlot.width : 320)
                                            : (leftSlot.visible ? leftSlot.width : 300))
        height: host.dropZone === "bottom" ? (bottomSlot.visible ? bottomSlot.height : 240) : host.height
    }

    Rectangle {
        visible: host.draggingPanel !== null && host.dropZone !== "" && host.dropZone !== "out"
                 && host.dropZone === host.draggingPanel.side
                 && (host.dropZone === "left" || host.dropZone === "right" || host.dropZone === "bottom")
        z: 9999
        color: "#2196f3"

        x: host.dropZone === "bottom" ? insertLinePos() : (host.dropZone === "right" ? rightSlot.x : leftSlot.x)
        y: host.dropZone === "bottom" ? bottomSlot.y : insertLinePos()
        width: host.dropZone === "bottom" ? 2 : (host.dropZone === "right" ? rightSlot.width : leftSlot.width)
        height: host.dropZone === "bottom" ? bottomSlot.height : 2
    }

    function insertLinePos() {
        var slot = slotFor(host.dropZone)
        if (!slot || !slot.visible) return 0
        var list = []
        var on = panelsOn(host.dropZone)
        for (var i = 0; i < on.length; i++) if (on[i] !== host.draggingPanel) list.push(on[i])
        if (host.dropIndex >= list.length) {

            var last = list[list.length - 1]
            if (host.dropZone === "bottom")
                return last ? (last.x + last.width) : 0
            else
                return last ? (last.y + last.height) : 0
        }
        var p = list[host.dropIndex]
        return host.dropZone === "bottom" ? p.x : p.y
    }

    DragGhost {
        visible: host.draggingPanel !== null
        label: host.draggingPanel ? host.draggingPanel.title : ""
        cx: host.ghostX; cy: host.ghostY
        fixedWidth: 150
    }

    Component {
        id: floatComp
        ApplicationWindow {
            id: win
            property var panel
            property alias body: bodyItem
            property bool tracking: false
            width: 440; height: 540
            title: panel ? panel.title : ""
            onClosing: {
                if (win.panel && win.panel.side === "float") host.dock(win.panel, win.panel.homeSide)
                Qt.callLater(win.destroy)
            }
            onXChanged: host.updateDrag(win)
            onYChanged: host.updateDrag(win)
            Component.onCompleted: Qt.callLater(function () { win.tracking = true })

            WindowSettings {
                key: "floatDock/" + (panel ? panel.title : "unknown")
                win: win
                defaultWidth: 440; defaultHeight: 540
            }

            Item { id: bodyItem; anchors.fill: parent }
        }
    }
}
