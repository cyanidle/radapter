local class = require "_lib.class"
local Doc = require "scada.model.doc"
local schema = require "scada.model.schema"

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

function Editor:init(view, schemas, config)
    self.view = view
    self.schemas = schemas or {}
    self.doc = Doc.new(config or {})
    self:push()
end

local function flatten(node, depth, out)
    local label = node.type
    if node.tag ~= nil and node.tag ~= "" then label = label .. "  ⟨" .. node.tag .. "⟩" end
    out[#out + 1] = { id = node.id, depth = depth, type = node.type, label = label }
    for _, child in ipairs(node.children or {}) do flatten(child, depth + 1, out) end
    return out
end

function Editor:derive()
    local objects = self.doc.objects
    local missing, fields, tags, missing_list, field_list = {}, {}, {}, {}, {}
    local names = {}
    for name in pairs(objects) do names[#names + 1] = name end
    table.sort(names)
    local object_list = {}
    for _, name in ipairs(names) do
        local object = objects[name]
        object_list[#object_list + 1] = { name = name, type = object.type, config = object.config }
        local s = self.schemas[object.type]
        if s then
            local m = schema.missing_required(object, s)
            if #m > 0 then
                missing[name] = m
                missing_list[#missing_list + 1] = { name = name, fields = m }
            end
        end
        local fs = schema.register_fields(object)
        if #fs > 0 then
            table.sort(fs)
            fields[name] = fs
            field_list[#field_list + 1] = { name = name, fields = fs }
            for _, f in ipairs(fs) do tags[#tags + 1] = name .. ":" .. f end
        end
    end
    table.sort(tags)
    return {
        objects = object_list,
        missing = missing,
        fields = fields,
        missing_list = missing_list,
        field_list = field_list,
        tags = tags,
        run_ready = #object_list > 0 and #missing_list == 0,
    }
end

function Editor:push()
    local doc = self.doc
    local derived = self:derive()
    self.view {
        object_list = derived.objects,
        config_pipes = doc.pipes,
        missing_list = derived.missing_list,
        field_list = derived.field_list,
        tag_options = derived.tags,
        run_ready = derived.run_ready,
        can_undo = doc:can_undo(),
        can_redo = doc:can_redo(),
        viz_json = json_encode(doc.visualization),
        viz_rows = flatten(doc.visualization.root, 0, {}),
    }
end

function Editor:to_config()
    return self.doc:to_config()
end

function Editor:load(config)
    self.doc:load(config)
    self:push()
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
        if cmd.wrap then
            doc:begin()
            changed = doc:insert_container(cmd.parent or "root", as_int(cmd.index), cmd.wrap, node) ~= false
        else
            doc:add_node(cmd.parent or "root", as_int(cmd.index), node)
            changed = true
        end
        self.last_added = node.id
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
        if cmd.wrap then
            changed = doc:group_node(cmd.id, cmd.parent or "root", as_int(cmd.index), cmd.wrap) ~= false
        else
            changed = doc:move_node(cmd.id, cmd.parent or "root", as_int(cmd.index))
        end
    elseif op == "prop" then
        changed = doc:set_prop(cmd.id, cmd.key, cmd.value)
    elseif op == "group" then
        changed = doc:group_node(cmd.id, cmd.parent or "root", as_int(cmd.index), cmd.type or "Row") ~= false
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
    elseif op == "obj_put" then
        changed = doc:put_object(cmd.name, cmd.type, cmd.config)
    elseif op == "obj_remove" then
        changed = doc:remove_object(cmd.name)
    elseif op == "obj_rename" then
        changed = doc:rename_object(cmd.from, cmd.to)
    elseif op == "pipe_add" then
        changed = doc:add_pipe(cmd.from, cmd.to, cmd.kind, cmd.key) ~= false
    elseif op == "pipe_remove" then
        changed = doc:remove_pipe(cmd.id)
    elseif op == "pipe_dir" then
        changed = doc:set_pipe_directive(cmd.id, cmd.kind, cmd.key)
    elseif op == "load" then
        self:load(cmd.config)
        return true
    end
    if changed then self:push() end
    return changed
end

return Editor
