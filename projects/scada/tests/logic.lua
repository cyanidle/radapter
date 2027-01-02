package.path = SCRIPT_DIR .. "/../../?.lua;" .. package.path

local Doc = require "scada.model.doc"
local schema = require "scada.model.schema"

local doc = Doc.new()
local root = doc.visualization.root
assert(root.id == "root" and root.type == "Column", "the root is a column with a fixed id")

local gauge = doc:add_node("root", nil, { type = "Gauge", tag = "slave1:status", label = "Status" })
local info = doc:add_node("root", nil, { type = "InfoDisplay", tag = "slave1:setpoint" })
assert(gauge.id and info.id and gauge.id ~= info.id, "new nodes get stable ids")
assert(#root.children == 2)

local kept = gauge.id
doc:move_node(gauge.id, "root", 2)
assert(root.children[2].id == kept and root.children[1].id == info.id, "a move keeps the id")
doc:move_node(gauge.id, "root", 1)
assert(root.children[1].id == kept, "a move to the front keeps the id")
doc:move_node(gauge.id, "root", nil)
assert(root.children[2].id == kept, "an append keeps the id")

local row = doc:add_node("root", 1, { type = "Row", spacing = 4 })
doc:move_node(info.id, row.id, nil)
assert(#row.children == 1 and row.children[1].id == info.id, "a node moves into a container")
assert(doc:move_node(row.id, info.id, 1) == false, "a node never moves into its own subtree")
assert(doc:move_node("root", row.id, 1) == false, "the root never moves")
assert(doc:move_node(info.id, gauge.id, 1) == false, "a leaf is not a container")

local dup = doc:duplicate_node(gauge.id)
assert(dup.id ~= gauge.id, "a duplicate gets a fresh id")
assert(dup.tag == gauge.tag, "a duplicate copies the properties")
assert(#root.children == 3)

local wrapped = doc:wrap_node(gauge.id, "Row")
assert(wrapped.type == "Row" and wrapped.children[1].id == gauge.id, "wrap keeps the node inside")
local expected_parent_index
for i, child in ipairs(root.children) do if child.id == wrapped.id then expected_parent_index = i end end
assert(expected_parent_index, "the wrapper takes the node's slot")

local before = #doc.connections
local conn = doc:add_connection { from = gauge.id, to = info.id, fromPort = "right", toPort = "left" }
assert(conn.id and conn.kind == "pipe" and #doc.connections == before + 1)
local side = doc:connections_of(info.id)
assert(#side == 1 and side[1].id == conn.id, "connections can be looked up by node")

doc:remove_node(gauge.id)
assert(#doc.connections == before, "removing a node drops its connections")
assert(doc:node(gauge.id) == nil)

local depth = 0
do
    local node, parent = doc:find(dup.id)
    while parent do depth = depth + 1; node = parent; parent = doc:parent_of(node.id) end
end
assert(depth >= 1, "parents walk up to the root")

assert(doc:can_undo() and not doc:can_redo())
local snap_nodes = #root.children
assert(doc:undo(), "undo restores the previous state")
assert(doc:node(gauge.id) ~= nil, "undo brings the removed node back")
assert(#doc.connections == before + 1, "undo brings its connection back")
assert(doc:can_redo())
assert(doc:redo(), "redo re-applies")
assert(doc:node(gauge.id) == nil and #doc.connections == before)

local mark = doc:snapshot()
doc:set_prop(info.id, "label", "Setpoint")
assert(doc:node(info.id).label == "Setpoint")
doc:undo()
assert(doc:node(info.id).label == nil, "a property edit is one undo step")
doc:redo()
assert(doc:node(info.id).label == "Setpoint")

local plain = Doc.new()
assert(not plain:can_undo() and not plain:undo() and not plain:can_redo() and not plain:redo())
local n = plain:add_node("root", nil, { type = "Spacer" })
assert(plain:node(n.id).type == "Spacer", "a spacer is a node")

local sp = {
    name = { ["[optional]"] = "string" },
    category = { ["[optional]"] = "string" },
    slave_id = "ushort",
    device = "radapter::modbus::MasterDevice",
    registers = { ["[has_default]"] = { ["<key>"] = { index = "int" } }, default = {} },
    poll_rate = { ["[has_default]"] = "uint", default = 500 },
    kind = { "big", "little" },
    callback = "function",
}
local fields = schema.fields(sp)
local names = {}
for _, f in ipairs(fields) do names[f.key] = f end
assert(names.name == nil and names.category == nil, "name and category are excluded by default")
assert(names.callback == nil, "a function field is not authored")
assert(names.slave_id and names.slave_id.required and names.slave_id.kind == "ushort")
assert(names.device and names.device.kind == "ref" and names.device.required)
assert(names.poll_rate and names.poll_rate.has_default and names.poll_rate.default == 500)
assert(names.kind and names.kind.kind == "enum" and #names.kind.options == 2)
assert(names.registers and names.registers.kind == "map")
assert(not names.registers.required, "a field with a default is not required")
assert(fields[1].required, "required fields come first")

local objects = {
    slave1 = { type = "ModbusSlave", config = { registers = { holding = { status = { index = 0 }, setpoint = { index = 1 } } } } },
    stream = { type = "RedisStream", config = {} },
}
local missing = {}
for _, k in ipairs(schema.missing_required(objects.slave1, sp)) do missing[k] = true end
assert(missing.device and missing.slave_id and missing.kind, "missing required fields are named")
assert(not missing.poll_rate and not missing.registers, "fields with defaults are not required")
assert(schema.name_error(objects, "", "") ~= "")
assert(schema.name_error(objects, "slave1", "") ~= "")
assert(schema.name_error(objects, "slave1", "slave1") == "")
assert(schema.name_error(objects, "fresh", "") == "")

local tags = schema.candidate_tags(objects)
assert(#tags == 2 and tags[1] == "slave1:setpoint" and tags[2] == "slave1:status",
    "tags are derived from the register tables: " .. table.concat(tags, ","))

local problems = schema.check {
    objects = { a = { type = "ModbusMaster", config = { device = { ref = "nope" } } } },
    pipes = {},
}
assert(#problems > 0, "a dangling reference is a config error")

local pushed = {}
local view = setmetatable({}, { __call = function(_, msg) pushed[#pushed + 1] = msg end })
local Editor = require "scada.app.editor"
local editor = Editor.new(view)
local function pushedState() return json_decode(pushed[#pushed].hmi_json) end
assert(#pushed == 1 and pushed[1].hmi_json, "the editor pushes its state on creation")
assert(editor:handle({ op = "add", type = "Gauge", parent = "root" }))
local gaugeId = pushedState().viz.root.children[1].id
assert(gaugeId, "an op pushes the new tree")
assert(editor:handle({ op = "add", type = "InfoDisplay", parent = "root" }))
local infoId = pushedState().viz.root.children[2].id
assert(editor:handle({ op = "connect", from = gaugeId, to = infoId }))
local connId = editor.last_connection
assert(pushedState().viz.connections[1].id == connId)
assert(editor:handle({ op = "conn_prop", id = connId, key = "color", value = "#f00" }))
assert(pushedState().viz.connections[1].color == "#f00")
assert(editor:handle({ op = "conn_prop", id = connId, key = "color", value = nil }))
assert(pushedState().viz.connections[1].color == nil, "an empty property clears the field")
assert(editor:handle({ op = "split", a = gaugeId, b = infoId, ratio = 0.25 }))
local weights = pushedState().viz.root.children
assert(weights[1].stretch == 1 and weights[2].stretch == 3, "a split shares the weight sum 4")
local pushes = #pushed
assert(editor:handle({ op = "copy", id = gaugeId }) == false and #pushed == pushes,
    "copying does not touch the document")
assert(editor:handle({ op = "paste", parent = "root" }))
local pastedState = pushedState()
assert(#pastedState.viz.root.children == 3 and pastedState.viz.root.children[3].type == "Gauge")
local pastedId = pastedState.viz.root.children[3].id
assert(editor:handle({ op = "cut", id = pastedId }))
assert(#pushedState().viz.root.children == 2)
assert(editor:handle({ op = "undo" }))
assert(#pushedState().viz.root.children == 3, "undo brings the cut node back")
assert(editor:handle({ op = "redo" }))
assert(#pushedState().viz.root.children == 2)
assert(editor:handle({ op = "disconnect", id = connId }))
assert(#pushedState().viz.connections == 0)
assert(editor:handle({ op = "undo" }))
assert(editor:handle({ op = "remove", id = gaugeId }))
assert(editor:handle({ op = "undo" }), "the last op can be undone")
assert(editor:handle({ op = "redo" }), "redo re-applies it")
assert(not editor:handle({ op = "nonexistent" }), "an unknown op changes nothing")

print("scada logic: ok")
shutdown()
