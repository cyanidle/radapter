local class = require "_lib.class"
local Doc = require "scada.model.doc"

local Editor = class()

local KINDS = {
    Gauge = function() return { type = "Gauge", tag = "", min = 0, max = 100, label = "Gauge", units = "" } end,
    InfoDisplay = function() return { type = "InfoDisplay", tag = "", label = "InfoDisplay", units = "" } end,
    Chart = function() return { type = "Chart", tag = "", timeFrame = 3600, label = "Chart", units = "" } end,
    Spacer = function() return { type = "Spacer", stretch = 1 } end,
    Custom = function() return { type = "Custom", source = "", tag = "" } end,
    Row = function() return { type = "Row", spacing = 8, children = {} } end,
    Column = function() return { type = "Column", spacing = 8, children = {} } end,
    Grid = function() return { type = "Grid", spacing = 8, columns = 2, children = {} } end,
    Flow = function() return { type = "Flow", spacing = 8, children = {} } end,
}

function Editor:init(view)
    self.view = view
    self.doc = Doc.new()
    self:push()
end

local function flatten(node, depth, out)
    local label = node.type
    if node.tag ~= nil and node.tag ~= "" then label = label .. "  ⟨" .. node.tag .. "⟩" end
    out[#out + 1] = { id = node.id, depth = depth, type = node.type, label = label }
    for _, child in ipairs(node.children or {}) do flatten(child, depth + 1, out) end
    return out
end

function Editor:push()
    local doc = self.doc
    local payload = {
        viz = doc.visualization,
        can_undo = doc:can_undo(),
        can_redo = doc:can_redo(),
    }
    self.view { hmi_json = json_encode(payload), viz_rows = flatten(doc.visualization.root, 0, {}) }
end

function Editor:make(type)
    local make = KINDS[type]
    assert(make, "editor: unknown node type " .. tostring(type))
    return make()
end

local function as_int(v, default)
    if v == nil then return default end
    return math.floor(tonumber(v) or default)
end

function Editor:handle(cmd)
    local doc = self.doc
    local op = cmd.op
    local changed = false
    if op == "add" then
        local node = self:make(cmd.type)
        if cmd.id then node.id = cmd.id end
        doc:add_node(cmd.parent or "root", as_int(cmd.index), node)
        self.last_added = node.id
        changed = true
    elseif op == "remove" then
        changed = doc:remove_node(cmd.id)
    elseif op == "duplicate" then
        local dup = doc:duplicate_node(cmd.id)
        changed = dup ~= false
        if dup then self.last_added = dup.id end
    elseif op == "copy" then
        self.clipboard = doc:node(cmd.id)
    elseif op == "cut" then
        local node = doc:node(cmd.id)
        if node and cmd.id ~= "root" then
            self.clipboard = node
            changed = doc:remove_node(cmd.id)
        end
    elseif op == "paste" then
        local pasted = doc:paste_node(cmd.parent or "root", as_int(cmd.index), self.clipboard)
        changed = pasted ~= false
        if pasted then self.last_added = pasted.id end
    elseif op == "wrap" then
        local wrapper = doc:wrap_node(cmd.id, cmd.type or "Row")
        changed = wrapper ~= false
        if wrapper then self.last_added = wrapper.id end
    elseif op == "move" then
        changed = doc:move_node(cmd.id, cmd.parent or "root", as_int(cmd.index))
    elseif op == "prop" then
        changed = doc:set_prop(cmd.id, cmd.key, cmd.value)
    elseif op == "split" then
        changed = doc:set_weights(cmd.a, cmd.b, cmd.ratio)
    elseif op == "connect" then
        local conn = doc:add_connection {
            from = cmd.from, to = cmd.to,
            fromPort = cmd.from_port or "right", toPort = cmd.to_port or "left",
            kind = cmd.kind, color = cmd.color, width = cmd.width,
            dash = cmd.dash, arrow = cmd.arrow, tag = cmd.tag,
        }
        self.last_connection = conn.id
        changed = true
    elseif op == "disconnect" then
        changed = doc:remove_connection(cmd.id)
    elseif op == "conn_prop" then
        for _, c in ipairs(doc.connections) do
            if c.id == cmd.id then
                doc:begin()
                if cmd.value == nil or cmd.value == "" then c[cmd.key] = nil else c[cmd.key] = cmd.value end
                changed = true
                break
            end
        end
    elseif op == "undo" then
        changed = doc:undo()
    elseif op == "redo" then
        changed = doc:redo()
    end
    if changed then self:push() end
    return changed
end

return Editor
