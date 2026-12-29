-- Hot reload, --pre-reload (passing and failing), --reload-exec, reload() from
-- Lua, watch-dir warnings, reload errors and graceful SIGINT/SIGTERM handling,
-- all driving real child radapter processes.

local os = require "os"
local lfs = require "lfs"

after(40000, function()
    log.error("reload test timed out")
    os.exit(1)
end)

local EXE = app_info().executable

local root = os.tmpname()
os.remove(root)
assert(lfs.mkdir(root), "cannot mkdir " .. root)

local function mkdir(path)
    assert(lfs.mkdir(path), "cannot mkdir " .. path)
    return path
end

local function write(path, text)
    local f = assert(io.open(path, "w"))
    f:write(text)
    f:close()
end

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function spawn(args)
    local proc = Process { program = EXE, arguments = args, merge_stderr = true }
    local buf = ""
    local exit_code
    pipe(proc, function(m)
        if m.stdout then buf = buf .. m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then exit_code = ev.exit_code end
    end)
    return proc, function() return buf end, function() return exit_code end
end

-- 1. a file change in a watched dir reloads after a passing --pre-reload
do
    local d = mkdir(root .. "/w1")
    local script = d .. "/s.lua"
    write(script, 'log "MARK v1"\n')
    local proc, out = spawn({ "-w", d, "--pre-reload", "true", script })
    wait_for("v1 mark", function() return out():find("MARK v1", 1, true) end)
    write(script, 'log "MARK v2"\n')
    wait_for("pre-reload line", function() return out():find("# Pre-reload: true", 1, true) end)
    wait_for("hot reload", function() return out():find("# Hot reload...", 1, true) end)
    wait_for("v2 mark", function() return out():find("MARK v2", 1, true) end)
    wait_for("reload done", function() return out():find("# Hot reload done.", 1, true) end)
    proc:Signal("TERM")
    wait_for("terminated by SIGTERM", function() return proc:State() == "not_running" end, 5000)
end

-- 2. a failing --pre-reload keeps the running instance; SIGINT still exits cleanly
do
    local d = mkdir(root .. "/w2")
    local script = d .. "/s.lua"
    write(script, 'log "KEEP v1"\n')
    local proc, out = spawn({ "-w", d, "--pre-reload", "false", script })
    wait_for("v1 mark", function() return out():find("KEEP v1", 1, true) end)
    write(script, 'log "KEEP v2"\n')
    wait_for("pre-reload failed", function()
        return out():find("# Pre-reload command failed", 1, true)
    end)
    sleep(300)
    assert(proc:State() == "running", "the instance stays up")
    assert(not out():find("KEEP v2", 1, true), "the failed reload must not restart the script")
    proc:Signal("INT")
    wait_for("terminated by SIGINT", function() return proc:State() == "not_running" end, 5000)
end

-- 3. --reload-exec re-execs the binary on a change
do
    local d = mkdir(root .. "/w3")
    local script = d .. "/s.lua"
    write(script, 'log "EXEC v1"\n')
    local proc, out = spawn({ "-w", d, "-r", script })
    wait_for("v1 mark", function() return out():find("EXEC v1", 1, true) end)
    write(script, 'log "EXEC v2"\n')
    wait_for("restart", function() return out():find("# Restart...", 1, true) end)
    wait_for("reexec", function() return out():find("# Re-exec:", 1, true) end)
    wait_for("v2 mark", function() return out():find("EXEC v2", 1, true) end, 5000)
    proc:Signal("INT")
    wait_for("reexec child exits", function() return proc:State() == "not_running" end, 5000)
end

-- 4. reload() from Lua performs the same hot reload without a watcher
do
    local counter = root .. "/runs"
    local script = root .. "/reload_from_lua.lua"
    write(script, string.format([[
local f = io.open(%q, "r")
local n = 0
if f then n = tonumber(f:read("*a")) or 0 f:close() end
n = n + 1
local w = assert(io.open(%q, "w"))
w:write(tostring(n))
w:close()
log("RUN " .. n)
if n == 1 then reload() else shutdown() end
]], counter, counter))
    local proc, out = spawn({ script })
    wait_for("run 1", function() return out():find("RUN 1", 1, true) end)
    wait_for("run 2", function() return out():find("RUN 2", 1, true) end, 5000)
    wait_for("reload done", function() return out():find("# Hot reload done.", 1, true) end)
    wait_for("exit after shutdown", function() return proc:State() == "not_running" end, 5000)
end

-- 5. several watch dirs, one of which does not exist: the bad one warns
do
    local d = mkdir(root .. "/w5")
    local proc, out = spawn({ "-w", "/nonexistent/radapter-dir", "-w", d, "-e", "log 'WATCHED'" })
    wait_for("watch warn", function() return out():find("# WARN: could not watch", 1, true) end)
    wait_for("watching line", function() return out():find("# Watching directory", 1, true) end)
    wait_for("eval output", function() return out():find("WATCHED", 1, true) end)
    proc:Signal("TERM")
    wait_for("watching process exits", function() return proc:State() == "not_running" end, 5000)
end

-- 6. a script that fails after the reload reports the hot reload error and exits 1
do
    local d = mkdir(root .. "/w6")
    local counter = root .. "/runs6"
    local script = d .. "/s.lua"
    local body = [[
local f = io.open(%q, "r")
local n = 0
if f then n = tonumber(f:read("*a")) or 0 f:close() end
n = n + 1
local w = assert(io.open(%q, "w"))
w:write(tostring(n))
w:close()
if n == 1 then
    log "FIRST RUN OK"
else
    error("boom after reload")
end
-- %d
]]
    write(script, string.format(body, counter, counter, 1))
    local proc, out, code = spawn({ "-w", d, script })
    wait_for("first run", function() return out():find("FIRST RUN OK", 1, true) end)
    write(script, string.format(body, counter, counter, 2))
    wait_for("reload failure reported", function()
        return out():find("boom after reload", 1, true) ~= nil
    end, 5000)
    wait_for("process exits after error", function()
        return proc:State() == "not_running"
    end, 5000)
    assert(code() == 1, "a failing reload exits with code 1, got " .. tostring(code()))
end

log.info("reload OK")
shutdown()
