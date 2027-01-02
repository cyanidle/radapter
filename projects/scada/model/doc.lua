local class = require "_lib.class"

local Doc = class()

local CONTAINERS = { Row = true, Column = true, Grid = true, Flow = true }

local function empty_root()
    return { id = "root", type = "Column", spacing = 8, children = {} }
end

function Doc:init(opts)
    opts = opts or {}
    self.visualization = opts.visualization or { root = empty_root() }
    self.visualization.connections = self.visualization.connections or {}
    self.connections = self.visualization.connections
    self._undo = {}
    self._redo = {}
    self._seq = opts.seq or 0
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
    return self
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
    return copy({ visualization = self.visualization, seq = self._seq })
end

local function restore(doc, snap)
    doc.visualization = copy(snap.visualization)
    doc.visualization.connections = doc.visualization.connections or {}
    doc.connections = doc.visualization.connections
    doc._seq = snap.seq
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
    target.children = target.children or {}
    local at = index or (#target.children + 1)
    if at > #target.children + 1 then at = #target.children + 1 end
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

function Doc:set_weights(a_id, b_id, ratio)
    local a, b = self:node(a_id), self:node(b_id)
    if not a or not b then return false end
    ratio = math.max(0.25, math.min(0.75, tonumber(ratio) or 0.5))
    self:begin()
    local total = 4
    local av = math.max(0.25, math.min(total - 0.25, math.floor(ratio * total * 4 + 0.5) / 4))
    a.stretch = av
    b.stretch = total - av
    return true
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
    return copy({ visualization = self.visualization })
end

return Doc
