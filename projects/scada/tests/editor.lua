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

local gaugeRect = layout()[gauge.id]
qt:click(math.floor(gaugeRect.x + gaugeRect.w / 4), math.floor(gaugeRect.y + gaugeRect.h / 4))
qt:wait(250)
assert(selected() == gauge.id, "the wrapped gauge is selected")
assert(qt:prop("act_spacer", "visible") == false, "a widget selection offers no spacer")

qt:click(math.floor(layout()["root"].x + 20), math.floor(layout()["root"].y + layout()["root"].h - 20))
qt:wait(250)
assert(selected() == "root", "a click on the empty canvas area selects the root: " .. selected())
qt:click_item("pal_Column")
qt:wait(400)
local column = kids()[#kids()]
assert(column.type == "Column", "the palette adds a Column to the root: " .. json_encode(kids()))
local columnRect = layout()[column.id]
qt:click(math.floor(columnRect.x + columnRect.w / 2), math.floor(columnRect.y + columnRect.h / 2))
qt:wait(300)
assert(selected() == column.id, "the empty container is selectable")
assert(qt:prop("act_spacer", "visible") == true, "a container selection offers a spacer")
qt:click_item("act_spacer")
qt:wait(400)
local columnAfter = kids()[#kids()]
assert(columnAfter.id == column.id and columnAfter.children[1].type == "Spacer",
    "the toolbar inserts a spacer into the selected container")
qt:key_click("Z", "ctrl")
qt:wait(400)
assert(#(kids()[#kids()].children or {}) == 0, "undo drops the spacer")
qt:key_click("Z", "ctrl")
qt:wait(400)
assert(#kids() == 3, "undo drops the palette column: " .. json_encode(kids()))

local beforeWrap = #kids()
local rootRect = layout()["root"]
local gaugeRow = layout()[gauge.id]
local a = qt:center("tree_" .. gauge.id)
qt:press(math.floor(a[1]), math.floor(a[2]))
qt:wait(150)
qt:move(math.floor(a[1] + 20), math.floor(a[2] + 20))
qt:wait(100)
qt:move(math.floor(rootRect.x + 8), math.floor(rootRect.y + 40))
qt:wait(200)
qt:move(math.floor(rootRect.x + 6), math.floor(rootRect.y + 60))
qt:wait(200)
qt:release(math.floor(rootRect.x + 6), math.floor(rootRect.y + 60))
qt:wait(450)
local afterGroup = kids()
assert(#afterGroup == beforeWrap, "the empty Row is pruned and a fresh one takes its place: "
    .. json_encode(afterGroup))
local freshRow = afterGroup[1]
assert(freshRow.type == "Row" and freshRow.children and freshRow.children[1]
       and freshRow.children[1].id == gauge.id,
    "the dragged node lands inside a fresh Row: " .. json_encode(afterGroup))
qt:key_click("Z", "ctrl")
qt:wait(400)
assert(#kids() == beforeWrap, "grouping is one undo step: " .. json_encode(kids()))
assert(layout()[gauge.id].y == gaugeRow.y, "the tree is unchanged after undo")

local rootR = layout()["root"]
local lastRect = layout()[kids()[#kids()].id]
local pal = qt:center("pal_Spacer")
qt:press(math.floor(pal[1]), math.floor(pal[2]))
qt:wait(120)
qt:move(math.floor(pal[1]), math.floor(pal[2] + 30))
qt:wait(100)
qt:move(math.floor(rootR.x + rootR.w - 10), math.floor(lastRect.y + lastRect.h / 2))
qt:wait(200)
qt:move(math.floor(rootR.x + rootR.w - 6), math.floor(lastRect.y + lastRect.h / 2))
qt:wait(200)
qt:release(math.floor(rootR.x + rootR.w - 6), math.floor(lastRect.y + lastRect.h / 2))
qt:wait(450)
local afterPal = kids()
assert(#afterPal == beforeWrap + 1, "a palette drop at the column edge spawns a Row: " .. json_encode(afterPal))
local palRow = nil
for _, child in ipairs(afterPal) do
    if child.type == "Row" and child.children and child.children[1]
       and child.children[1].type == "Spacer" then palRow = child end
end
assert(palRow ~= nil and palRow.id ~= afterPal[1].id,
    "the new widget arrives inside the fresh Row: " .. json_encode(afterPal))
qt:key_click("Z", "ctrl")
qt:wait(400)
assert(#kids() == beforeWrap, "undo drops the palette Row: " .. json_encode(kids()))

local spare = kids()[#kids()]
local spareRect = layout()[spare.id]
qt:click(math.floor(spareRect.x + spareRect.w / 4), math.floor(spareRect.y + spareRect.h / 4))
qt:wait(250)
assert(selected() == spare.id, "the last widget is selected")

local insideRow = layout()[gauge.id]
qt:click(math.floor(insideRow.x + insideRow.w / 4), math.floor(insideRow.y + insideRow.h / 4))
qt:wait(250)
assert(selected() == gauge.id, "the gauged row child is selected")
qt:key_click("X", "ctrl")
qt:wait(450)
assert(#kids() == beforeWrap - 1, "cutting the last child prunes its Row: " .. json_encode(kids()))
assert(selected() == gauge.id, "the cut node stays the selection")
qt:key_click("V", "ctrl")
qt:wait(450)
assert(#kids() == beforeWrap, "paste drops it back into the column: " .. json_encode(kids()))
assert(kids()[#kids()].type == "Gauge", "the pasted widget is a Gauge")

qt:key_click("Z", "ctrl")
qt:wait(400)
qt:key_click("Z", "ctrl")
qt:wait(400)
assert(#kids() == beforeWrap, "undo restores the row and removes the copy: " .. json_encode(kids()))
local restored = layout()[gauge.id]
qt:click(math.floor(restored.x + restored.w / 4), math.floor(restored.y + restored.h / 4))
qt:wait(250)
assert(selected() == gauge.id, "the restored gauge is selectable")

print("scada editor: ok")
shutdown()
