-- Lua functions handed to QML (a global property of QML{}, or a value in a message)
-- become JS functions returning a promise: the call runs on the instance loop and
-- resolves with the JSON round-trip of the Lua result, or rejects with the Lua error.
-- The closure itself stays on the instance side and is released when the JS function
-- is collected — otherwise every message carrying a function would pin it for the
-- whole lifetime of the instance.
-- The reverse direction works the same way: a function created in QML arrives in Lua
-- as a callable returning a promise, so it can be awaited like any other async call.
-- Run with --gui (offscreen).

local qt = QML_Tester()

local view = QML {
    url = "./Probe.qml",
    properties = {
        greet = function(name) return "hello " .. name end,
    },
}
view { onDouble = function(x) return x * 2 end }

-- a value the Qt thread sets asynchronously: poll instead of assuming a fixed delay
local function wait_prop(name, want)
    local got
    for _ = 1, 50 do
        got = qt:prop("probe", name)
        if got == want then return got end
        qt:wait(100)
    end
    return got
end

local prop = wait_prop("fromProp", "hello world")
assert(prop == "hello world", "a property function: got " .. tostring(prop))

view { run = 21 }
local model = wait_prop("fromModel", 42)
assert(model == 42, "a message function: got " .. tostring(model))

view { onDouble = function(x) error("boom") end }
view { run = 1 }
local err
for _ = 1, 50 do
    err = tostring(qt:prop("probe", "fromError"))
    if err:find("boom") then break end
    qt:wait(100)
end
assert(err:find("boom"), "a raising call rejects the promise: " .. err)

local weak = setmetatable({}, { __mode = "v" })
for i = 1, 20 do
    local f = function() return i end
    weak[i] = f
    view { onDouble = f }
end
qt:wait(300)
qt:gc()
qt:wait(300)
collectgarbage()
collectgarbage()
local alive = 0
for i = 1, 20 do
    if weak[i] then alive = alive + 1 end
end
assert(alive <= 2, "only the callable the model still references stays alive, got " .. alive)

-- reverse direction: QML sends functions to Lua, which calls them and awaits the result
local calls = {}
pipe(view, function(msg)
    local p = msg.call
    if not p then return end
    local fn, arg = p.fn, 41
    if p.kind == "nested" then
        fn, arg = p.list[1].fn, "hi"
    elseif p.kind == "promise" then
        arg = 7
    end
    local res, err = fn(arg):await()
    calls[p.kind] = err ~= nil and tostring(err) or res
end)

local function ask(kind)
    view { ask = kind }
    local got
    for _ = 1, 50 do
        got = calls[kind]
        if got ~= nil then break end
        qt:wait(100)
    end
    return got
end

local value = ask("value")
assert(value == 42, "a QML function called from Lua: got " .. tostring(value))

local promise = ask("promise")
assert(promise == 42, "a QML function returning a promise: got " .. tostring(promise))

local nested = ask("nested")
assert(nested == "hi!", "a QML function nested in a list: got " .. tostring(nested))

local failed = tostring(ask("error"))
assert(failed:find("nope") ~= nil, "a throwing QML function rejects: " .. failed)

-- a call still pending when the instance shuts down must be failed on the loop thread
-- (never resolved or destroyed from the Qt thread, which would touch a dead Lua state)
view { ask = "pending" }
qt:wait(200)

log.info("qml_functions OK ({} of 20 callables pinned)", alive)
shutdown(200)
