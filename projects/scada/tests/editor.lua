package.path = SCRIPT_DIR .. "/../../?.lua;" .. package.path
args = { "config", "ui-no-persist" }

local qt = QML_Tester()
require("scada.app.config").open(false)
qt:wait(900)
qt:click(160, 45)
qt:wait(700)

local function state() return json_decode(qt:prop("hmiEditor", "stateText")) end
local function layout() return json_decode(qt:prop("hmiEditor", "layoutText")) end
local function kids() return state().viz.root.children end
local function selected() return qt:prop("hmiEditor", "selectedId") end
local function selectedConn() return qt:prop("hmiEditor", "selectedConn") end

qt:click_item("pal_Gauge")
qt:wait(350)
qt:click_item("pal_InfoDisplay")
qt:wait(400)
local first = kids()
assert(#first == 2, "the palette adds widgets to the selected container: " .. json_encode(first))
local gauge, info = first[1], first[2]

local lay = layout()
local g, i = lay[gauge.id], lay[info.id]
assert(g and i and i.y > g.y + g.h, "the column stacks the widgets: " .. qt:prop("hmiEditor", "layoutText"))

qt:click(math.floor(g.x + g.w / 2), math.floor(g.y + g.h / 4))
qt:wait(300)
assert(selected() == gauge.id, "a canvas click selects the widget")

qt:press(math.floor(g.x + g.w), math.floor(g.y + g.h / 2))
qt:wait(120)
qt:move(math.floor(i.x + i.w / 2), math.floor(i.y + i.h / 2))
qt:wait(120)
qt:move(math.floor(i.x + 4), math.floor(i.y + i.h / 2))
qt:wait(120)
qt:release(math.floor(i.x + 4), math.floor(i.y + i.h / 2))
qt:wait(400)
local conns = state().viz.connections
assert(#conns == 1, "a port drag creates a connection: " .. json_encode(conns))
local conn = conns[1]
assert(conn.from == gauge.id and conn.to == info.id, "the connection joins the two nodes")
assert(conn.fromPort == "right" and conn.toPort == "left",
    "the drop picks the nearest port: " .. json_encode(conn))

local p1x, p1y = g.x + g.w + 24, g.y + g.h / 2
local p2x, p2y = i.x - 24, i.y + i.h / 2
qt:click(math.floor((p1x + p2x) / 2), math.floor((p1y + p2y) / 2))
qt:wait(300)
assert(selectedConn() == conn.id, "clicking the pipe selects the connection")

qt:key_click("Delete")
qt:wait(350)
assert(#state().viz.connections == 0, "Delete drops the selected connection")
qt:key_click("Z", "ctrl")
qt:wait(350)
assert(#state().viz.connections == 1, "undo restores the connection")

qt:click(math.floor(g.x + g.w / 2), math.floor(g.y + g.h / 4))
qt:wait(250)
assert(selected() == gauge.id, "the gauge is selected again")
qt:click_item("act_wrap_row")
qt:wait(400)
local wrapped = kids()
assert(#wrapped == 2 and wrapped[1].type == "Row", "the toolbar wraps the node: " .. json_encode(wrapped))
assert(wrapped[1].children[1].id == gauge.id, "the wrapped node keeps its id")

qt:click(math.floor(g.x + g.w / 2), math.floor(g.y + g.h / 4))
qt:wait(250)
assert(selected() == gauge.id, "the gauge is selected inside the row")
qt:key_click("C", "ctrl")
qt:wait(200)
qt:key_click("Escape")
qt:wait(200)
assert(selected() == "", "Escape deselects")
qt:key_click("V", "ctrl")
qt:wait(400)
local pasted = kids()
assert(#pasted == 3, "paste appends to the root: " .. json_encode(pasted))
assert(pasted[3].type == "Gauge" and pasted[3].id ~= gauge.id, "the pasted node is a fresh one")

qt:key_click("Z", "ctrl")
qt:wait(400)
assert(#kids() == 2, "undo removes the pasted node")
qt:key_click("Z", "ctrl", "shift")
qt:wait(400)
assert(#kids() == 3, "redo brings it back")

local c = qt:center("divider_root_0")
qt:press(math.floor(c[1]), math.floor(c[2]))
qt:wait(120)
qt:move(math.floor(c[1]), math.floor(c[2]) - 60)
qt:wait(120)
qt:move(math.floor(c[1]), math.floor(c[2]) - 120)
qt:wait(120)
qt:release(math.floor(c[1]), math.floor(c[2]) - 120)
qt:wait(450)
local split = kids()
assert(split[1].stretch and split[2].stretch, "the divider handle sets the weights: " .. json_encode(split))
assert(math.abs(split[1].stretch + split[2].stretch - 4) < 0.001, "the weights share one sum")
assert(split[1].stretch < split[2].stretch,
    "dragging the divider up shrinks the first child: " .. json_encode(split))
local laySplit = layout()
assert(laySplit[kids()[2].id].h > 64, "the weight grows the second row child")

local gaugeRect = layout()[gauge.id]
qt:click(math.floor(gaugeRect.x + gaugeRect.w / 4), math.floor(gaugeRect.y + gaugeRect.h / 4))
qt:wait(250)
assert(selected() == gauge.id, "the wrapped gauge is selected")
qt:key_click("X", "ctrl")
qt:wait(400)
assert(#(kids()[1].children or {}) == 0, "cut removes the gauge from the row")

local rowRect = layout()[kids()[1].id]
qt:click(math.floor(rowRect.x + rowRect.w / 2), math.floor(rowRect.y + rowRect.h / 2))
qt:wait(300)
assert(selected() == kids()[1].id, "an empty container stays clickable")
qt:key_click("V", "ctrl")
qt:wait(400)
assert(#kids()[1].children == 1, "paste puts the gauge back into the row")

print("scada editor: ok")
shutdown()
