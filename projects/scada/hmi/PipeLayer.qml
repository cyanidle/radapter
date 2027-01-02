import QtQuick 2.13

Item {
    id: layer

    property var rects: ({})
    property var connections: []
    property string selectedConn: ""
    property bool design: false
    property real lineWidth: 2

    signal selectRequested(string connId)

    readonly property var ports: ["left", "right", "top", "bottom"]

    function portVector(port) {
        if (port === "left") return { x: -1, y: 0 }
        if (port === "right") return { x: 1, y: 0 }
        if (port === "top") return { x: 0, y: -1 }
        return { x: 0, y: 1 }
    }

    function portPoint(id, port) {
        var r = rects[id]
        if (!r) return null
        if (port === "left") return { x: r.x, y: r.y + r.h / 2 }
        if (port === "right") return { x: r.x + r.w, y: r.y + r.h / 2 }
        if (port === "top") return { x: r.x + r.w / 2, y: r.y }
        return { x: r.x + r.w / 2, y: r.y + r.h }
    }

    function ortho(a, dirA, b, dirB) {
        var margin = 24
        var p1 = { x: a.x + dirA.x * margin, y: a.y + dirA.y * margin }
        var p2 = { x: b.x + dirB.x * margin, y: b.y + dirB.y * margin }
        var pts = [a, p1]
        if (dirA.x !== 0) {
            var mx = (p1.x + p2.x) / 2
            pts.push({ x: mx, y: p1.y })
            pts.push({ x: mx, y: p2.y })
        } else {
            var my = (p1.y + p2.y) / 2
            pts.push({ x: p1.x, y: my })
            pts.push({ x: p2.x, y: my })
        }
        pts.push(p2)
        pts.push(b)
        return pts
    }

    function pointsFor(c) {
        var a = portPoint(c.from, c.fromPort || "right")
        var b = portPoint(c.to, c.toPort || "left")
        if (!a || !b) return null
        return ortho(a, portVector(c.fromPort || "right"), b, portVector(c.toPort || "left"))
    }

    function distance(px, py, a, b) {
        var dx = b.x - a.x, dy = b.y - a.y
        var len = dx * dx + dy * dy
        var t = len > 0 ? ((px - a.x) * dx + (py - a.y) * dy) / len : 0
        t = Math.max(0, Math.min(1, t))
        var cx = a.x + t * dx, cy = a.y + t * dy
        return Math.hypot(px - cx, py - cy)
    }

    function hitConn(x, y) {
        for (var i = connections.length - 1; i >= 0; i--) {
            var pts = pointsFor(connections[i])
            if (!pts) continue
            for (var j = 1; j < pts.length; j++) {
                if (distance(x, y, pts[j - 1], pts[j]) < 8) return connections[i].id
            }
        }
        return ""
    }

    onRectsChanged: paint.requestPaint()
    onConnectionsChanged: paint.requestPaint()
    onSelectedConnChanged: paint.requestPaint()
    onWidthChanged: paint.requestPaint()
    onHeightChanged: paint.requestPaint()

    Canvas {
        id: paint
        anchors.fill: parent
        onPaint: layer.draw(getContext("2d"))
    }

    function draw(ctx) {
        ctx.clearRect(0, 0, width, height)
        ctx.lineCap = "round"
        ctx.lineJoin = "round"
        for (var i = 0; i < connections.length; i++) {
            var c = connections[i]
            var pts = pointsFor(c)
            if (!pts) continue
            var selected = c.id === selectedConn
            ctx.save()
            ctx.strokeStyle = selected ? "#1565c0" : (c.color || "#607d8b")
            ctx.lineWidth = selected ? (c.width || 2) + 2 : (c.width || 2)
            if (c.dash === true) ctx.setLineDash([6, 4])
            ctx.beginPath()
            ctx.moveTo(pts[0].x, pts[0].y)
            for (var j = 1; j < pts.length; j++) ctx.lineTo(pts[j].x, pts[j].y)
            ctx.stroke()
            ctx.setLineDash([])
            if (c.arrow !== false) drawHead(ctx, pts[pts.length - 2], pts[pts.length - 1], ctx.strokeStyle)
            ctx.restore()
            if (design) drawPorts(ctx, c, selected)
        }
    }

    function drawHead(ctx, from, to, color) {
        var angle = Math.atan2(to.y - from.y, to.x - from.x)
        var size = 8
        ctx.fillStyle = color
        ctx.beginPath()
        ctx.moveTo(to.x, to.y)
        ctx.lineTo(to.x - size * Math.cos(angle - Math.PI / 7), to.y - size * Math.sin(angle - Math.PI / 7))
        ctx.lineTo(to.x - size * Math.cos(angle + Math.PI / 7), to.y - size * Math.sin(angle + Math.PI / 7))
        ctx.closePath()
        ctx.fill()
    }

    function drawPorts(ctx, c, selected) {
        if (!selected) return
        var ports = [["from", c.from, c.fromPort || "right"], ["to", c.to, c.toPort || "left"]]
        for (var i = 0; i < ports.length; i++) {
            var p = portPoint(ports[i][1], ports[i][2])
            if (!p) continue
            ctx.beginPath()
            ctx.arc(p.x, p.y, 5, 0, Math.PI * 2)
            ctx.fillStyle = "#ffffff"
            ctx.fill()
            ctx.strokeStyle = "#1565c0"
            ctx.lineWidth = 2
            ctx.stroke()
        }
    }
}
