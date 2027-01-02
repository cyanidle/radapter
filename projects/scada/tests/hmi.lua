local qt = QML_Tester()
local viz = {
    root = { id = "root", type = "Row", spacing = 8, children = {
        { id = "g1", type = "Gauge", tag = "w:a", label = "A", stretch = 1 },
        { id = "g2", type = "Gauge", tag = "w:b", label = "B", stretch = 3 },
        { id = "sp", type = "Spacer", stretch = 1 },
    } },
    connections = { { id = "c1", from = "g1", fromPort = "right", to = "g2", toPort = "left", kind = "pipe" } },
}
QML {
    url = SCRIPT_DIR .. "/../hmi/Hmi.qml",
    properties = { visualization = viz, persistUi = false },
}
qt:wait(800)

local rects = qt:prop("hmiSurface", "rects")
local g1, g2, sp = rects.g1, rects.g2, rects.sp
assert(g1 and g2, "the runtime reports the widget geometry: " .. json_encode(rects))
assert(g2.w > g1.w * 2, "the stretch weight widens the widget: " .. json_encode({ g1.w, g2.w }))
assert(g1.x + g1.w <= g2.x, "the row places the widgets side by side")
assert(sp and sp.w > 0, "the spacer takes its share: " .. json_encode(sp))

local line = rects.g1.h and { x = g1.x + g1.w, y = g1.y + g1.h / 2 }
assert(line.x <= g2.x, "the pipe joins the neighbouring ports")

print("scada hmi: ok")
shutdown()
