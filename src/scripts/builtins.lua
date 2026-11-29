function call_all(table, ...)
    assert(type(table) == "table", "table expected as first arg")
    for _, v in ipairs(table) do
        v(...)
    end
end

function wrap(key, sep)
    assert(type(key) == "string", "string expected as first arg")
    return function(msg)
        return set({}, key, msg, sep)
    end
end

function unwrap(key, sep)
    assert(type(key) == "string", "string expected as first arg")
    return function(msg)
        return get(msg, key, sep)
    end
end

-- Keep only one key path while preserving its original nesting. Returning nil
-- for a missing key makes pipe's function wrapper suppress that message.
-- An empty key is an explicit identity filter.
function filter(key, sep)
    key = key or ""
    assert(type(key) == "string", "string expected as first arg")
    if key == "" then
        return function(msg)
            return msg
        end
    end
    return function(msg)
        local value = get(msg, key, sep)
        if value == nil then return nil end
        return set({}, key, value, sep)
    end
end

-- Recursively overlay an options table without mutating either input. Maps are
-- merged by key; non-empty lists replace the default list so configuration can
-- override e.g. a plugin's default obstacles as one value. An empty override
-- replaces a default only when that default is already a non-empty list (Lua
-- has no native empty-list/empty-map distinction).
local function is_list(value)
    return type(value) == "table" and #value > 0
end

---@param defaults table?
---@param overrides table?
---@return table
function merge(defaults, overrides)
    assert(defaults == nil or type(defaults) == "table", "table or nil expected as first arg")
    assert(overrides == nil or type(overrides) == "table", "table or nil expected as second arg")
    if overrides and (is_list(overrides) or is_list(defaults)) then
        local list = {}
        for index, value in ipairs(overrides) do
            list[index] = type(value) == "table" and merge(nil, value) or value
        end
        return list
    end
    local result = {}
    for key, value in pairs(defaults or {}) do
        result[key] = type(value) == "table" and merge(value, nil) or value
    end
    for key, value in pairs(overrides or {}) do
        result[key] = type(value) == "table" and merge(result[key], value) or value
    end
    return result
end

---Return a CLI argument: a named `key=value` one by its key, or a positional
---one by its 1-based index. The engine hands `args` over already reshaped, so
---scripts never parse tokens. Without a fallback a missing argument is an
---error; pass one explicitly — even `nil` — to get a default.
---@param name string|integer
---@param ... any  explicit fallback, returned when the argument is missing
function get_arg(name, ...)
    local value = args[name]
    if value ~= nil then return value end
    local fallback = ...
    if select('#', ...) > 0 then return fallback end
    error(("missing CLI argument '%s'"):format(tostring(name)), 2)
end

---Fail on a named CLI argument the script did not declare. After
---split_args(), an unknown key in `args` is almost always a typo, and the
---default the script silently falls back to is never what the operator
---meant. `spec` is the table of accepted argument names (its keys); only
---string keys are checked. Shown by nothing in the engine — the script's
---top-of-file comment is the human-facing interface.
---@param spec table
function check_args(spec)
    assert(type(spec) == "table", "table expected as first arg")
    for key in pairs(args) do
        if type(key) == "string" and spec[key] == nil then
            error(("unknown argument '%s'; radapter --help <script> lists the interface"):format(key), 2)
        end
    end
end

local function connect(target, ipipe)
    local all = target:get_listeners()
    assert(type(all) == "table", ":get_listeners() should return a table")
    local listener = function(msg, sender)
        local ok, err = xpcall(ipipe.call, debug.traceback, ipipe, msg, sender)
        if not ok then
            if err == __exit_marker then
                return
            end
            log.error("In (Pipe): {}", err)
        end
    end
    all[#all + 1] = listener
    return listener
end

function notify_all(worker, msg, sender)
    call_all(worker:get_listeners(), msg, sender or worker)
end

function create_worker(on_msg)
    return setmetatable({
        __listeners = {},
        get_listeners = function (self)
            return self.__listeners
        end,
        call = function(self, msg, sender)
            on_msg(self, msg, sender)
        end
    }, {
        __call = function (self, msg, sender)
            on_msg(self, msg, sender)
        end
    })
end

-- TODO: maybe reuse create_worker() here
local function wrap_func(f)
    return create_worker(function(self, msg, sender)
        local temp = f(msg)
        if temp ~= nil then
            notify_all(self, temp, sender)
        end
    end)
end

function pipe(first, ...)
    assert(first ~= nil, "expected at least 1 argument")
    local toPipe = {first, ...}
    local res = nil
    local curr = nil
    local subs = {}
    for i, v in ipairs(toPipe) do
        local t = type(v)
        if t == "function" then
            v = wrap_func(v)
        elseif t ~= "table" and t ~= "userdata" then
            error("function, table or userdata expected at arg "..i)
        end
        if not v.get_listeners then
            v = wrap_func(v)
        elseif not v:get_listeners() then
            error("Pipe target #"..i.." is not Pipable")
        end
        if curr ~= nil then
            subs[#subs + 1] = {curr, connect(curr, v)}
        end
        curr = v
        if res == nil then
            res = curr
        end
    end
    assert(res ~= nil, "expected at least on param")
    local function cancel()
        for _, sub in ipairs(subs) do
            local target, fn = sub[1], sub[2]
            local listeners = target:get_listeners()
            for j = #listeners, 1, -1 do
                if listeners[j] == fn then
                    table.remove(listeners, j)
                    break
                end
            end
        end
    end
    return cancel
end

function on(worker, part, handler)
    return pipe(worker, unwrap(part), handler)
end

-- Linked pair of anonymous workers bridging the `key` namespace (neither is
-- registered in `workers`). Calling `up` with {key = X} emits X from `down`;
-- calling `down` with X emits {key = X} from `up`. Each side notifies the
-- *other's* listeners, so `pipe(transport, up)` + `pipe(up, transport)` do not
-- echo. Wire `up` to the transport, hand `down` to a child component.
function pair(key, sep)
    assert(type(key) == "string", "string expected as first arg")
    local up, down
    up = create_worker(function(_, msg, sender)
        local inner = get(msg, key, sep)
        if inner ~= nil then
            notify_all(down, inner, sender)
        end
    end)
    down = create_worker(function(_, msg, sender)
        notify_all(up, set({}, key, msg, sep), sender)
    end)
    return up, down
end

-- Lua-side analog of the QML model's branch(): returns a worker exchanging
-- *unwrapped* messages with `parent` under the `key` namespace. Composable:
-- the result is itself a valid parent for nested branch() calls.
function branch(parent, key, sep)
    local up, down = pair(key, sep)
    pipe(parent, up)
    pipe(up, parent)
    return down
end

-- SCRIPT_DIR/SCRIPT_PATH point at the file being *executed*: EvalFile sets
-- them for the main script; this override retargets them for the duration of
-- every require() so required modules resolve their own siblings/assets.
local lua_require = require
function require(name)
    local path = package.searchpath and package.searchpath(name, package.path)
    if not path then
        return lua_require(name)
    end
    local wasPath, wasDir = SCRIPT_PATH, SCRIPT_DIR
    SCRIPT_PATH = path
    SCRIPT_DIR = path:match("^(.-)[/\\][^/\\]*$") or "."
    local ok, res = pcall(lua_require, name)
    SCRIPT_PATH, SCRIPT_DIR = wasPath, wasDir
    if not ok then
        error(res, 2)
    end
    return res
end

-- Cross-version compatability
unpack = unpack or table.unpack
table.unpack = table.unpack or unpack
table.pack = table.pack or function(...)
    return { n = select('#', ...), ... }
end

function make_service(request, responce, timeout)
    timeout = timeout or 3000
    local reqs = {}
    local check_delta = 500
    each(check_delta, function ()
        local count = 0
        local toRemove = {}
        for k, v in pairs(reqs) do
            local time_left = v.timeout
            if (time_left <= check_delta) then
                count = count + 1
                toRemove[count] = k
            else
                v.timeout = time_left - check_delta
            end
        end
        for _, v in ipairs(toRemove) do
            local cb = reqs[v].cb
            reqs[v] = nil
            cb(nil, "Timeout error")
        end
    end)
    pipe(responce, function (msg)
        local id = msg.id
        local found = reqs[id]
        if found then
            local cb = found.cb
            reqs[id] = nil
            cb(msg)
        else
            log.warn("Service response with id:{} -> handler not found (maybe timeout)", id)
        end
    end)
    return function (req, callback)
        assert(type(req) == "table", "table expected for arg#1")
        local id = next_id() --simpler to make u32 number in C
        req.id = id
        reqs[id] = {
            timeout = timeout,
            cb = callback,
        }
        request(req)
    end
end
