-- Engine API visible from Lua: schema() overloads, workers[name] lookup, the
-- unavailable-feature stubs, and the log/shutdown handler error paths (run in
-- child processes so their stderr output can be inspected).

local os = require "os"

after(15000, function()
    log.error("instance_api test timed out")
    os.exit(1)
end)

local EXE = app_info().executable

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function expect_error(fn, what)
    local ok, err = pcall(fn)
    assert(not ok, "'" .. what .. "' must raise")
    assert(tostring(err):find(what, 1, true), "unexpected error: " .. tostring(err))
end

local function spawn(code)
    local proc = Process { program = EXE, arguments = { "-e", code }, merge_stderr = true }
    local buf, exit_code = "", nil
    pipe(proc, function(m)
        if m.stdout then buf = buf .. m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then exit_code = ev.exit_code end
    end)
    return proc, function() return buf end, function() return exit_code end
end

-- schema() with no names, one name, several names and a non-string argument
do
    local all = schema()
    assert(type(all) == "table", "schema() must return a table")
    assert(all.STDIO ~= nil and all.RedisCache ~= nil and all.Http ~= nil,
        "schema() must cover every registered worker")
    local one = schema("STDIO")
    assert(type(one) == "table" and one.framing ~= nil, "schema('STDIO') is the STDIO config")
    assert(schema("NoSuchWorker") == nil, "an unknown worker has no schema")
    local two = schema("STDIO", "RedisCache", 42)
    assert(two.STDIO ~= nil and two.RedisCache ~= nil, "named schemas are returned")
    assert(two.Http == nil, "unnamed workers are filtered out")
end

-- workers[name] reads the Lua object of a live worker, nil otherwise
do
    local w = TestWorker { name = "api_probe", delay = 100 }
    assert(workers["api_probe"] == w, "workers[name] must return the worker")
    assert(workers["no.such.worker"] == nil, "an unknown worker name is nil")
    w:destroy()
    wait_for("worker removal", function() return workers["api_probe"] == nil end)
end

-- unavailable-feature stubs report the cause instead of a nil call error
if not RADAPTER_GUI then
    expect_error(function() QML {} end, "QML worker is unavailable")
    expect_error(function() QML_Tester() end, "QML_Tester is unavailable")
end
do
    local ok, err = pcall(function() return tags.endpoints end)
    if not ok then
        assert(tostring(err):find("tag API is unavailable", 1, true),
            "expected the tag stub error, got: " .. tostring(err))
    end
end

-- an error in the log handler is reported, the handler keeps working
do
    local _, out, code = spawn([[
log.set_handler(function() error("handler boom") end)
log.info("trigger")
after(200, function() log.set_handler(nil) end)
after(400, shutdown)
]])
    wait_for("log handler error", function()
        return out():find("log handler", 1, true) and out():find("handler boom", 1, true)
    end)
    wait_for("log handler child exit", function() return code() ~= nil end)
    assert(code() == 0, "log handler child must exit 0")
    log.info("log handler error path OK")
end

-- an error in an on_shutdown handler is reported; the remaining handlers run
do
    local _, out, code = spawn([[
on_shutdown(function() error("shut boom") end)
on_shutdown(function() log "SECOND HANDLER" end)
shutdown()
]])
    wait_for("shutdown handler child exit", function() return code() ~= nil end)
    assert(code() == 0, "shutdown handler child must exit 0")
    assert(out():find("on_shutdown", 1, true) and out():find("shut boom", 1, true),
        "expected the shutdown handler error: " .. out())
    assert(out():find("SECOND HANDLER", 1, true),
        "the second shutdown handler must still run: " .. out())
    log.info("shutdown handler error path OK")
end

-- os.exit from a shutdown handler sets the exit code
do
    local _, out, code = spawn([[
on_shutdown(function() os.exit(3) end)
shutdown()
]])
    wait_for("exit handler child exit", function() return code() ~= nil end)
    assert(code() == 3, "os.exit(3) from on_shutdown must exit 3, got " .. tostring(code())
        .. ": " .. out())
    log.info("shutdown handler os.exit OK")
end

-- a second shutdown() is a no-op
do
    local _, out, code = spawn([[
shutdown()
shutdown()
log "AFTER DOUBLE"
]])
    wait_for("double shutdown child exit", function() return code() ~= nil end)
    assert(code() == 0, "double shutdown child must exit 0")
    assert(out():find("AFTER DOUBLE", 1, true), "the script continues after shutdown(): " .. out())
    log.info("double shutdown OK")
end

log.info("instance_api OK")
shutdown()
