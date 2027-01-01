local M = {}

local function callable(v)
    if type(v) == "function" then return true end
    local mt = getmetatable(v)
    return mt ~= nil and mt.__call ~= nil
end

local function is_inline_object(v)
    return type(v) == "table" and type(v.type) == "string"
        and type(v.config) == "table" and callable(_G[v.type])
end

local function sorted(t)
    local keys = {}
    for k in pairs(t) do keys[#keys + 1] = k end
    table.sort(keys, function(a, b)
        local ta, tb = type(a), type(b)
        if ta == tb and (ta == "number" or ta == "string") then return a < b end
        return tostring(a) < tostring(b)
    end)
    return keys
end

local function child_path(path, key)
    if type(key) == "number" then
        return path .. "[" .. key .. "]"
    end
    return path .. "." .. tostring(key)
end

local function walk_refs(value, path, out)
    if type(value) ~= "table" then return end
    if type(value.ref) == "string" then
        out[#out + 1] = { name = value.ref, path = path }
        return
    end
    if is_inline_object(value) then
        walk_refs(value.config, path .. ".config", out)
        return
    end
    for _, k in ipairs(sorted(value)) do
        walk_refs(value[k], child_path(path, k), out)
    end
end

local PIPE_KEYS = { from = true, to = true, wrap = true, unwrap = true, on = true }
local PIPE_DIRECTIVES = { "wrap", "unwrap", "on" }

function M.check(config)
    local problems = {}
    local function add(fmt, ...)
        problems[#problems + 1] = string.format(fmt, ...)
    end

    if type(config) ~= "table" then
        add("config: table expected")
        return problems
    end

    local objects = config.objects or {}
    if type(objects) ~= "table" then
        add("objects: table expected")
        objects = {}
    end

    local names = sorted(objects)
    local deps = {}

    for _, name in ipairs(names) do
        local entry = objects[name]
        local at = "objects." .. tostring(name)
        if type(entry) ~= "table" then
            add("%s: table expected", at)
        else
            if type(entry.type) ~= "string" then
                add("%s.type: string expected", at)
            elseif not callable(_G[entry.type]) then
                add("%s: unknown type '%s'", at, tostring(entry.type))
            end
            if entry.config ~= nil and type(entry.config) ~= "table" then
                add("%s.config: table expected", at)
            else
                local refs = {}
                walk_refs(entry.config or {}, at .. ".config", refs)
                local list, seen = {}, {}
                for _, r in ipairs(refs) do
                    if objects[r.name] == nil then
                        add("%s: unknown reference '%s'", r.path, r.name)
                    elseif not seen[r.name] then
                        seen[r.name] = true
                        list[#list + 1] = r.name
                    end
                end
                table.sort(list)
                deps[name] = list
            end
        end
    end

    local mark, cycle_reported = {}, false
    local function visit(name, stack)
        if mark[name] == "done" then return end
        if mark[name] == "open" then
            if not cycle_reported then
                cycle_reported = true
                local from = 1
                for i = 1, #stack do
                    if stack[i] == name then from = i break end
                end
                local chain = {}
                for i = from, #stack do chain[#chain + 1] = tostring(stack[i]) end
                chain[#chain + 1] = tostring(name)
                add("objects.%s: dependency cycle %s", tostring(name), table.concat(chain, " -> "))
            end
            return
        end
        mark[name] = "open"
        stack[#stack + 1] = name
        for _, dep in ipairs(deps[name] or {}) do visit(dep, stack) end
        stack[#stack] = nil
        mark[name] = "done"
    end
    for _, name in ipairs(names) do visit(name, {}) end

    local pipes = config.pipes
    if pipes ~= nil and type(pipes) ~= "table" then
        add("pipes: table expected")
    elseif pipes ~= nil then
        local listed = {}
        for _, k in ipairs(sorted(pipes)) do
            if type(k) == "number" then listed[#listed + 1] = k
            else add("pipes: list expected, got key '%s'", tostring(k)) end
        end
        for _, i in ipairs(listed) do
            local p = pipes[i]
            local at = "pipes[" .. i .. "]"
            if type(p) ~= "table" then
                add("%s: table expected", at)
            else
                for _, side in ipairs({ "from", "to" }) do
                    if type(p[side]) ~= "string" then
                        add("%s.%s: string expected", at, side)
                    elseif objects[p[side]] == nil then
                        add("%s: unknown %s '%s'", at, side == "from" and "source" or "target", p[side])
                    end
                end
                local directives = 0
                for _, d in ipairs(PIPE_DIRECTIVES) do
                    if p[d] ~= nil then
                        directives = directives + 1
                        if type(p[d]) ~= "string" or p[d] == "" then
                            add("%s.%s: non-empty string expected", at, d)
                        end
                    end
                end
                if directives > 1 then
                    add("%s: only one of wrap, unwrap, on", at)
                end
                for _, k in ipairs(sorted(p)) do
                    if not PIPE_KEYS[k] then
                        add("%s.%s: unknown key", at, tostring(k))
                    end
                end
            end
        end
    end

    return problems
end

function M.build(config, opts)
    opts = opts or {}
    local problems = M.check(config)
    if #problems > 0 then
        error("declare.build:\n" .. table.concat(problems, "\n"), 2)
    end

    local objects = config.objects or {}
    local built, order, connects = {}, {}, {}
    local resolve, instantiate, stop

    instantiate = function(name)
        local worker = built[name]
        if worker ~= nil then return worker end
        local entry = objects[name]
        local cfg = resolve(entry.config or {})
        cfg.name = cfg.name or name
        worker = _G[entry.type](cfg)
        built[name] = worker
        order[#order + 1] = { name = name, worker = worker }
        return worker
    end

    resolve = function(value)
        if type(value) ~= "table" then return value end
        if type(value.ref) == "string" then return instantiate(value.ref) end
        if is_inline_object(value) then
            return _G[value.type](resolve(value.config))
        end
        local out = {}
        for k, v in pairs(value) do out[k] = resolve(v) end
        return out
    end

    local stopped = nil
    stop = function()
        if stopped ~= nil then return stopped end
        for i = #connects, 1, -1 do
            if connects[i] ~= nil then connects[i]() end
        end
        local pending = {}
        for i = #order, 1, -1 do
            local entry = order[i]
            local w = entry.worker
            local method = w ~= nil and (w.shutdown or w.destroy) or nil
            if method ~= nil then
                local ok, res = pcall(method, w)
                if not ok then
                    log.warn("declare: stopping '{}' failed: {}", entry.name, res)
                elseif w.shutdown ~= nil then
                    pending[#pending + 1] = res
                end
            end
        end
        stopped = gather(pending)
        return stopped
    end
    local ctl = { stop = stop }

    local ok, err = pcall(function()
        if opts.only ~= nil then
            local requested = {}
            for k, v in pairs(opts.only) do
                if type(k) == "number" then requested[v] = true
                elseif v then requested[k] = true end
            end
            for _, name in ipairs(sorted(requested)) do
                if objects[name] == nil then
                    error("unknown object '" .. tostring(name) .. "'", 0)
                end
                instantiate(name)
            end
        else
            for _, name in ipairs(sorted(objects)) do instantiate(name) end
        end

        if opts.pipes ~= false then
            for _, p in ipairs(config.pipes or {}) do
                local from, to = built[p.from], built[p.to]
                if from ~= nil and to ~= nil then
                    local cancel
                    if p.wrap ~= nil then cancel = pipe(from, wrap(p.wrap), to)
                    elseif p.unwrap ~= nil then cancel = pipe(from, unwrap(p.unwrap), to)
                    elseif p.on ~= nil then cancel = on(from, p.on, to)
                    else cancel = pipe(from, to) end
                    connects[#connects + 1] = cancel
                end
            end
        end
    end)

    if not ok then
        if #order > 0 then pcall(function() return stop():await() end) end
        error("declare.build: " .. tostring(err), 0)
    end
    return built, ctl
end

local function read_file(path)
    local f, err = io.open(path, "r")
    if not f then
        error("declare: could not open '" .. path .. "': " .. tostring(err), 3)
    end
    local data = f:read("*a")
    f:close()
    return data
end

local function write_file(path, data)
    local f, err = io.open(path, "w")
    if not f then
        error("declare: could not open '" .. path .. "' for writing: " .. tostring(err), 3)
    end
    f:write(data)
    f:close()
end

local function redis(params)
    return RedisCache {
        name = "declare_io_" .. next_id(),
        host = params.host,
        port = params.port,
        db = params.db,
    }
end

function M.load(params)
    assert(type(params) == "table", "declare.load: params table expected")
    if params.path ~= nil then
        return json_decode(read_file(params.path))
    end
    if params.key == nil then
        error("declare.load: provide 'path' or 'key'", 2)
    end
    local cache = redis(params)
    local ok, res = pcall(function()
        local flat = cache:Exec("HGETALL", { params.key }):await()
        local config = { objects = {}, pipes = {} }
        for i = 1, #flat, 2 do
            local field, value = flat[i], flat[i + 1]
            if field:sub(1, 1) == "@" then
                config[field:sub(2)] = json_decode(value)
            else
                config.objects[field] = json_decode(value)
            end
        end
        return config
    end)
    cache:shutdown():await()
    if not ok then error(res, 2) end
    return res
end

function M.save(params)
    assert(type(params) == "table", "declare.save: params table expected")
    local config = params.config
    assert(type(config) == "table", "declare.save: 'config' table expected")
    if params.path == nil and params.key == nil then
        error("declare.save: provide 'path' and/or 'key'", 2)
    end
    if params.path ~= nil then
        write_file(params.path, json_encode(config, { pretty = true }))
    end
    if params.key ~= nil then
        local cache = redis(params)
        local ok, err = pcall(function()
            local objects = config.objects or {}
            local fields = {}
            for _, name in ipairs(sorted(objects)) do
                fields[#fields + 1] = name
                fields[#fields + 1] = json_encode(objects[name])
            end
            fields[#fields + 1] = "@pipes"
            fields[#fields + 1] = json_encode(config.pipes or {})
            for _, k in ipairs(sorted(config)) do
                if k ~= "objects" and k ~= "pipes" then
                    fields[#fields + 1] = "@" .. tostring(k)
                    fields[#fields + 1] = json_encode(config[k])
                end
            end
            cache:Exec("DEL", { params.key }):await()
            table.insert(fields, 1, params.key)
            cache:Exec("HSET", fields):await()
        end)
        cache:shutdown():await()
        if not ok then error(err, 2) end
    end
end

return M
