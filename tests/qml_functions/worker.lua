-- A Lua function handed to QML (a global property of QML{}, or a value in a message)
-- becomes a JS function returning a promise: the call runs on the instance loop and
-- resolves with the JSON round-trip of the Lua result, or rejects with the Lua error.
-- The closure itself stays on the instance side and is released when the JS function
-- is collected — otherwise every message carrying a function would pin it for the
-- whole lifetime of the instance. Run with --gui (offscreen).

local qt = QML_Tester()

local view = QML {
    url = "./Probe.qml",
    properties = {
        greet = function(name) return "hello " .. name end,
    },
}
view { onDouble = function(x) return x * 2 end }

qt:wait(500)
local prop = qt:prop("probe", "fromProp")
assert(prop == "hello world", "a property function: got " .. tostring(prop))

view { run = 21 }
qt:wait(300)
local model = qt:prop("probe", "fromModel")
assert(model == 42, "a message function: got " .. tostring(model))

view { onDouble = function(x) error("boom") end }
view { run = 1 }
qt:wait(300)
local err = qt:prop("probe", "fromError")
assert(tostring(err):find("boom"), "a raising call rejects the promise: " .. tostring(err))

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

log.info("qml_functions OK ({} of 20 callables pinned)", alive)
shutdown()
