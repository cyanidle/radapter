local class = require "_lib.class"

local Doc = class()

local CONTAINERS = { Row = true, Column = true, Grid = true, Flow = true }

local function empty_root()
    return { id = "root", type = "Column", spacing = 8, children = {} }
end

function Doc:init(opts)
    opts = opts or {}
    self.objects = opts.objects or {}
    self.pipes = opts.pipes or {}
    self.visualization = opts.visualization or { root = empty_root() }
    self.visualization.connections = self.visualization.connections or {}
    self.connections = self.visualization.connections
    self._undo = {}
    self._redo = {}
    self._seq = opts.seq or 0
    self._pipe_seq = 0
    self:normalize()
end

function Doc.is_container(node)
    return node ~= nil and CONTAINERS[node.type] == true
end

function Doc:new_id(prefix)
    self._seq = self._seq + 1
    return (prefix or "n") .. tostring(self._seq)
end

function Doc:normalize()
    local function visit(node)
        if node.id == nil then node.id = self:new_id() end
        if Doc.is_container(node) and node.children == nil then node.children = {} end
        local n = node.id:match("^n(%d+)$")
        if n and tonumber(n) > self._seq then self._seq = tonumber(n) end
        if node.children then
            for _, child in ipairs(node.children) do visit(child) end
        end
    end
    visit(self.visualization.root)
    for _, c in ipairs(self.connections) do
        if c.id == nil then c.id = self:new_id("c") end
    end
    for _, p in ipairs(self.pipes) do
        if p.id == nil then p.id = self:new_pipe_id() end
        local n = p.id:match("^p(%d+)$")
        if n and tonumber(n) > self._pipe_seq then self._pipe_seq = tonumber(n) end
    end
    return self
end

function Doc:new_pipe_id()
    self._pipe_seq = self._pipe_seq + 1
    return "p" .. tostring(self._pipe_seq)
end

function Doc:find(id)
    local function walk(node, parent, index)
        if node.id == id then return node, parent, index end
        if node.children then
            for i, child in ipairs(node.children) do
                local found, p, idx = walk(child, node, i)
                if found then return found, p, idx end
            end
        end
        return nil
    end
    return walk(self.visualization.root, nil, nil)
end

function Doc:node(id)
    return (self:find(id))
end

function Doc:parent_of(id)
    local node, parent = self:find(id)
    return parent
end

function Doc:index_of(id)
    local node, parent, index = self:find(id)
    return index
end

local function copy(value)
    if type(value) ~= "table" then return value end
    local out = {}
    for k, v in pairs(value) do out[k] = copy(v) end
    return out
end

function Doc:snapshot()
    return copy({
        objects = self.objects,
        pipes = self.pipes,
        visualization = self.visualization,
        seq = self._seq,
        pipe_seq = self._pipe_seq,
    })
end

local function restore(doc, snap)
    doc.objects = copy(snap.objects)
    doc.pipes = copy(snap.pipes)
    doc.visualization = copy(snap.visualization)
    doc.visualization.connections = doc.visualization.connections or {}
    doc.connections = doc.visualization.connections
    doc._seq = snap.seq
    doc._pipe_seq = snap.pipe_seq
end

function Doc:begin()
    self._undo[#self._undo + 1] = self:snapshot()
    self._redo = {}
end

function Doc:undo()
    if #self._undo == 0 then return false end
    self._redo[#self._redo + 1] = self:snapshot()
    restore(self, table.remove(self._undo))
    return true
end

function Doc:redo()
    if #self._redo == 0 then return false end
    self._undo[#self._undo + 1] = self:snapshot()
    restore(self, table.remove(self._redo))
    return true
end

function Doc:can_undo() return #self._undo > 0 end
function Doc:can_redo() return #self._redo > 0 end

function Doc:is_descendant(id, ancestor_id)
    if id == ancestor_id then return true end
    local node = self:node(id)
    if not node then return false end
    local current = self:parent_of(id)
    while current do
        if current.id == ancestor_id then return true end
        current = self:parent_of(current.id)
    end
    return false
end

function Doc:add_node(parent_id, index, node)
    local parent = self:node(parent_id)
    assert(parent, "add_node: no node " .. tostring(parent_id))
    assert(Doc.is_container(parent), "add_node: " .. tostring(parent.type) .. " is not a container")
    self:begin()
    node.id = node.id or self:new_id()
    parent.children = parent.children or {}
    local at = index or (#parent.children + 1)
    table.insert(parent.children, at, node)
    return node
end

function Doc:remove_node(id)
    if id == self.visualization.root.id then return false end
    local node, parent, index = self:find(id)
    if not node then return false end
    self:begin()
    table.remove(parent.children, index)
    self:prune(parent.id)
    local kept = {}
    for _, c in ipairs(self.connections) do
        if not self:is_descendant(c.from, id) and not self:is_descendant(c.to, id) then
            kept[#kept + 1] = c
        end
    end
    self.visualization.connections = kept
    self.connections = kept
    return true
end

function Doc:prune(container_id)
    if container_id == self.visualization.root.id then return end
    local node, up, idx = self:find(container_id)
    if node and up and Doc.is_container(node) and node.children and #node.children == 0 then
        table.remove(up.children, idx)
    end
end

function Doc:move_node(id, parent_id, index)
    if id == self.visualization.root.id then return false end
    local node, parent, from_index = self:find(id)
    if not node then return false end
    if not self:node(parent_id) then return false end
    if self:is_descendant(parent_id, id) then return false end
    local target = self:node(parent_id)
    if not Doc.is_container(target) then return false end
    self:begin()
    table.remove(parent.children, from_index)
    if parent.id ~= parent_id then self:prune(parent.id) end
    target.children = target.children or {}
    local at = index or (#target.children + 1)
    if at > #target.children + 1 then at = #target.children + 1 end
    if at < 1 then at = 1 end
    table.insert(target.children, at, node)
    return true
end

function Doc:paste_node(parent_id, index, node)
    local parent = self:node(parent_id)
    if not node or not parent or not Doc.is_container(parent) then return false end
    local pasted = copy(node)
    local function renumber(n)
        n.id = self:new_id()
        if n.children then for _, c in ipairs(n.children) do renumber(c) end end
    end
    self:begin()
    renumber(pasted)
    parent.children = parent.children or {}
    local at = index or (#parent.children + 1)
    if at > #parent.children + 1 then at = #parent.children + 1 end
    table.insert(parent.children, at, pasted)
    return pasted
end

function Doc:duplicate_node(id)
    local node, parent, index = self:find(id)
    if not node then return false end
    return self:paste_node(parent.id, index + 1, node)
end

function Doc:wrap_node(id, container_type)
    local node, parent, index = self:find(id)
    if not node then return false end
    assert(Doc.is_container({ type = container_type }), "wrap_node: " .. tostring(container_type))
    self:begin()
    local wrapper = { id = self:new_id(), type = container_type, spacing = 8, children = { node } }
    parent.children[index] = wrapper
    return wrapper
end

function Doc:set_prop(id, key, value)
    local node = self:node(id)
    if not node then return false end
    self:begin()
    if value == nil or value == "" then node[key] = nil else node[key] = value end
    return true
end

function Doc:insert_container(parent_id, index, container_type, node)
    local parent = self:node(parent_id)
    if not parent or not Doc.is_container(parent) then return false end
    assert(Doc.is_container({ type = container_type }), "insert_container: " .. tostring(container_type))
    local wrapper = { id = self:new_id(), type = container_type, spacing = 8, children = {} }
    if node then
        node.id = node.id or self:new_id()
        wrapper.children[1] = node
    end
    parent.children = parent.children or {}
    local at = index or (#parent.children + 1)
    if at > #parent.children + 1 then at = #parent.children + 1 end
    if at < 1 then at = 1 end
    table.insert(parent.children, at, wrapper)
    return wrapper
end

function Doc:group_node(id, parent_id, index, container_type)
    if id == self.visualization.root.id then return false end
    local node, parent, from_index = self:find(id)
    if not node then return false end
    if not self:node(parent_id) or self:is_descendant(parent_id, id) then return false end
    self:begin()
    table.remove(parent.children, from_index)
    if parent.id ~= parent_id then self:prune(parent.id) end
    local at = index
    if parent.id == parent_id and at ~= nil and from_index <= at then at = at - 1 end
    return self:insert_container(parent_id, at, container_type, node) or false
end

function Doc:add_connection(conn)
    conn.id = conn.id or self:new_id("c")
    conn.kind = conn.kind or "pipe"
    self:begin()
    self.connections[#self.connections + 1] = conn
    return conn
end

function Doc:remove_connection(id)
    for i, c in ipairs(self.connections) do
        if c.id == id then
            self:begin()
            table.remove(self.connections, i)
            return true
        end
    end
    return false
end

function Doc:connections_of(node_id)
    local out = {}
    for _, c in ipairs(self.connections) do
        if c.from == node_id or c.to == node_id then out[#out + 1] = c end
    end
    return out
end

function Doc:to_config()
    local pipes = {}
    for i, p in ipairs(self.pipes) do
        local out = {}
        for k, v in pairs(p) do
            if k ~= "id" then out[k] = v end
        end
        pipes[i] = out
    end
    return copy({ objects = self.objects, pipes = pipes, visualization = self.visualization })
end

local DIRECTIVES = { "wrap", "unwrap", "on" }

local function directive_fields(p)
    for _, d in ipairs(DIRECTIVES) do
        if p[d] ~= nil then return d, p[d] end
    end
    return nil
end

function Doc:put_object(name, obj_type, config)
    if name == nil or name == "" or obj_type == nil then return false end
    self:begin()
    self.objects[name] = { type = obj_type, config = copy(config or {}) }
    return true
end

function Doc:remove_object(name)
    if self.objects[name] == nil then return false end
    self:begin()
    self.objects[name] = nil
    local kept = {}
    for _, p in ipairs(self.pipes) do
        if p.from ~= name and p.to ~= name then kept[#kept + 1] = p end
    end
    self.pipes = kept
    return true
end

function Doc:rename_object(from, to)
    if self.objects[from] == nil or from == to then return false end
    if to == nil or to == "" or self.objects[to] ~= nil then return false end
    self:begin()
    self.objects[to] = self.objects[from]
    self.objects[from] = nil
    for _, p in ipairs(self.pipes) do
        if p.from == from then p.from = to end
        if p.to == from then p.to = to end
    end
    return true
end

function Doc:pipe_of(id)
    for _, p in ipairs(self.pipes) do
        if p.id == id then return p end
    end
end

function Doc:has_pipe(from, to, kind, key)
    for _, p in ipairs(self.pipes) do
        if p.from == from and p.to == to then
            local d, k = directive_fields(p)
            if kind == nil or kind == "pipe" or kind == "" then
                if d == nil then return true end
            elseif d == kind and k == key then
                return true
            end
        end
    end
    return false
end

function Doc:add_pipe(from, to, kind, key)
    if from == nil or to == nil or from == to then return false end
    if self.objects[from] == nil or self.objects[to] == nil then return false end
    if kind ~= nil and kind ~= "" and kind ~= "pipe" then
        local ok = false
        for _, d in ipairs(DIRECTIVES) do if d == kind then ok = true end end
        if not ok then return false end
        key = tostring(key or ""):match("^%s*(.-)%s*$")
        if key == "" then return false end
    else
        kind, key = nil, nil
    end
    if self:has_pipe(from, to, kind, key) then return false end
    self:begin()
    local p = { id = self:new_pipe_id(), from = from, to = to }
    if kind then p[kind] = key end
    self.pipes[#self.pipes + 1] = p
    return p
end

function Doc:remove_pipe(id)
    for i, p in ipairs(self.pipes) do
        if p.id == id then
            self:begin()
            table.remove(self.pipes, i)
            return true
        end
    end
    return false
end

function Doc:set_pipe_directive(id, kind, key)
    local p = self:pipe_of(id)
    if not p then return false end
    local next_kind, next_key = nil, nil
    if kind ~= nil and kind ~= "" and kind ~= "pipe" then
        local ok = false
        for _, d in ipairs(DIRECTIVES) do if d == kind then ok = true end end
        if not ok then return false end
        next_key = tostring(key or ""):match("^%s*(.-)%s*$")
        if next_key == "" then return false end
        next_kind = kind
    end
    local cur_kind, cur_key = directive_fields(p)
    if cur_kind == next_kind and cur_key == next_key then return false end
    self:begin()
    for _, d in ipairs(DIRECTIVES) do p[d] = nil end
    if next_kind then p[next_kind] = next_key end
    return true
end

function Doc:load(config)
    local opts = config or {}
    self.objects = copy(opts.objects or {})
    self.pipes = copy(opts.pipes or {})
    self.visualization = copy(opts.visualization or { root = empty_root() })
    self.visualization.connections = self.visualization.connections or {}
    self.connections = self.visualization.connections
    self._undo, self._redo = {}, {}
    self._seq, self._pipe_seq = 0, 0
    self:normalize()
    return self
end

return Doc
