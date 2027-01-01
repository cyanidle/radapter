local declare = require "declare"

local M = {}

local PRIMITIVES = {
    string = true, bool = true, int = true, uint = true, ushort = true,
    ulong = true, uchar = true, qlonglong = true, float32 = true, uuid = true,
}

local function is_obj(fs)
    return type(fs) == "table" and fs["<key>"] == nil and #fs == 0
end

local function is_optional(fs)
    return type(fs) == "table" and fs["[optional]"] ~= nil
end

local function is_default(fs)
    return type(fs) == "table" and fs["[has_default]"] ~= nil
end

local function is_map(fs)
    return type(fs) == "table" and fs["<key>"] ~= nil
end

local function is_vector(fs)
    return type(fs) == "table" and #fs == 1 and type(fs[1]) == "table"
end

local function is_enum(fs)
    return type(fs) == "table" and #fs > 0 and not is_vector(fs)
end

local function unwrap(fs)
    if is_optional(fs) then return fs["[optional]"] end
    if is_default(fs) then return fs["[has_default]"] end
    return fs
end

function M.kind(fs)
    if is_enum(fs) then return "enum" end
    if is_map(fs) then return "map" end
    if is_vector(fs) then return "list" end
    if type(fs) == "table" then return "object" end
    local base = tostring(fs):match("^(%S+)")
    if not PRIMITIVES[base] then return "ref" end
    if base == "bool" then return "bool" end
    return base
end

function M.required(fs)
    if type(fs) == "string" then
        return fs:find("%[") == nil and fs:match("^(%S+)") ~= "function"
    end
    if type(fs) ~= "table" then return false end
    return fs["[optional]"] == nil and fs["[has_default]"] == nil
end

function M.fields(schema, opts)
    opts = opts or {}
    local exclude = opts.exclude or { name = true, category = true }
    local out = {}
    for key, raw in pairs(schema or {}) do
        local base = tostring(unwrap(raw)):match("^(%S+)")
        if not exclude[key] and base ~= "function" then
            local inner = unwrap(raw)
            out[#out + 1] = {
                key = key,
                kind = M.kind(inner),
                schema = inner,
                raw = raw,
                required = M.required(raw),
                optional = is_optional(raw),
                has_default = is_default(raw),
                default = is_default(raw) and raw["default"] or nil,
                options = is_enum(inner) and inner or nil,
            }
        end
    end
    table.sort(out, function(a, b)
        if a.required ~= b.required then return a.required end
        return a.key < b.key
    end)
    return out
end

function M.required_keys(schema)
    local out = {}
    for _, field in ipairs(M.fields(schema, { exclude = {} })) do
        if field.required then out[#out + 1] = field.key end
    end
    return out
end

function M.missing_required(object, schema)
    local out = {}
    local config = (object and object.config) or {}
    for _, key in ipairs(M.required_keys(schema)) do
        local v = config[key]
        if v == nil or v == "" then
            out[#out + 1] = key
        elseif type(v) == "table" and next(v) == nil then
            out[#out + 1] = key
        end
    end
    return out
end

function M.name_error(objects, name, owned)
    name = (name or ""):match("^%s*(.-)%s*$")
    if name == "" then return "Name is required" end
    if objects[name] ~= nil and name ~= owned then return "Name already in use" end
    return ""
end

function M.register_fields(object)
    local out = {}
    if not object or (object.type ~= "ModbusMaster" and object.type ~= "ModbusSlave") then
        return out
    end
    local regs = (object.config or {}).registers or {}
    for _, group in pairs(regs) do
        if type(group) == "table" then
            for field in pairs(group) do out[#out + 1] = field end
        end
    end
    return out
end

function M.candidate_tags(objects)
    local out = {}
    for name, object in pairs(objects or {}) do
        for _, field in ipairs(M.register_fields(object)) do
            out[#out + 1] = name .. ":" .. field
        end
    end
    table.sort(out)
    return out
end

function M.check(config)
    return declare.check(config)
end

return M
