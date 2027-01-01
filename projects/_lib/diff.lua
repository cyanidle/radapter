local function diff(a, b)
    if a == b then return nil end
    if a == nil then return { replace = b } end
    if b == nil then return { remove = true } end
    if type(a) ~= "table" or type(b) ~= "table" then return { replace = b } end
    local out = { set = {}, del = {} }
    local changed = false
    for k in pairs(a) do
        if b[k] == nil then
            out.del[k] = true
            changed = true
        end
    end
    for k, v in pairs(b) do
        if a[k] == nil then
            out.set[k] = { replace = v }
            changed = true
        else
            local d = diff(a[k], v)
            if d then
                out.set[k] = d
                changed = true
            end
        end
    end
    if not changed then return nil end
    return out
end

local function patch(a, d)
    if d == nil then return a end
    if d.remove then return nil end
    if d.replace ~= nil then return d.replace end
    local out = {}
    if type(a) == "table" then
        for k, v in pairs(a) do out[k] = v end
    end
    for k in pairs(d.del or {}) do out[k] = nil end
    for k, sub in pairs(d.set or {}) do
        out[k] = patch(out[k], sub)
    end
    return out
end

local function equal(a, b)
    return diff(a, b) == nil
end

local function copy(value)
    if type(value) ~= "table" then return value end
    local out = {}
    for k, v in pairs(value) do out[k] = copy(v) end
    return out
end

return { diff = diff, patch = patch, equal = equal, copy = copy }
