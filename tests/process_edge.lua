-- Process worker edge cases: configuration errors, spawn failures, stdin types
-- and EOF, the extra methods (Start/Pid/State/Signal/Write/Terminate/Kill),
-- working_dir and kill escalation on destroy.

local os = require "os"

after(20000, function()
    log.error("process_edge test timed out")
    os.exit(1)
end)

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 5000) / 20) do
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

local logged = {}
log.set_handler(function(m)
    logged[#logged + 1] = tostring(m.msg)
end)
local function logs_contain(needle)
    for _, line in ipairs(logged) do
        if line:find(needle, 1, true) then return true end
    end
    return false
end

-- 1. an empty program is rejected
expect_error(function() return Process { program = "" } end, "'program' must not be empty")

-- 2. a program that cannot be started reports the error event
do
    local proc = Process { program = "/no-such-program-radapter", autostart = false }
    local err, started = nil, false
    pipe(proc.events, function(ev)
        if ev.error then err = ev.error end
        if ev.started then started = true end
    end)
    proc:Start()
    wait_for("failed start event", function() return err ~= nil end)
    assert(err == "FailedToStart", "unexpected error event: " .. tostring(err))
    assert(not started, "a failed spawn must not emit started")
    assert(proc:State() == "not_running")
    assert(proc:Pid() == 0)
    assert(logs_contain("process error: FailedToStart"), "spawn failure must be logged")
    err = nil
    proc:Start()
    wait_for("second failed start", function() return err ~= nil end)
end

-- 3. autostart=false: nothing runs until Start, messages are ignored
do
    local proc = Process { program = "sleep", arguments = { "30" }, autostart = false }
    assert(proc:State() == "not_running" and proc:Pid() == 0)
    proc "ignored"
    wait_for("ignored stdin warn", function()
        return logs_contain("stdin write ignored: process not running")
    end)
    local started_pid
    local finished = false
    pipe(proc.events, function(ev)
        if ev.started then started_pid = ev.started end
        if ev.finished then finished = true end
    end)
    proc:Start()
    wait_for("started", function() return started_pid ~= nil end)
    assert(proc:State() == "running")
    assert(proc:Pid() == started_pid, "Pid() reports the child pid")
    proc:Start()
    wait_for("already running warn", function() return logs_contain("already running") end)
    expect_error(function() proc:Signal() end, "Signal(name_or_num): missing argument")
    expect_error(function() proc:Signal("BOGUS") end, "unknown signal name 'BOGUS'")
    expect_error(function() proc:Signal("") end, "unknown signal name")
    expect_error(function() proc:Signal("SIGNOPE") end, "unknown signal name 'NOPE'")
    expect_error(function() proc:Signal(999) end, "Signal: kill(")
    proc:Signal(0)
    proc:Signal("sigterm")
    wait_for("terminated", function() return finished end)
    assert(proc:State() == "not_running")
    expect_error(function() proc:Signal("INT") end, "process not running")
    proc:Terminate()
    proc:Kill()
    proc:CloseStdin()
end

-- 4. stdin accepts strings and bytes; other values are rejected; EOF exits cat
do
    local proc = Process { program = "cat" }
    local out = ""
    local finished = false
    pipe(proc, function(m)
        if m.stdout then out = out .. m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then finished = true end
    end)
    wait_for("cat started", function() return proc:State() == "running" end)
    proc "hello"
    wait_for("echo hello", function() return out:find("hello", 1, true) end)
    assert(proc:Write(bytes("ab")) == 2, "Write(bytes) returns the byte count")
    wait_for("echo ab", function() return out:find("ab", 1, true) end)
    assert(proc:Write("cd") == 2, "Write(string) returns the byte count")
    wait_for("echo cd", function() return out:find("cd", 1, true) end)
    expect_error(function() proc:Write() end, "Write(data): missing data argument")
    proc { not_a_string = true }
    wait_for("stdin type warn", function()
        return logs_contain("only strings/bytes can be written to stdin")
    end)
    proc:CloseStdin()
    wait_for("cat exit on EOF", function() return finished end)
    proc:CloseStdin()
end

-- 5. working_dir sets the child's cwd
do
    local tmp = os.getenv("TMPDIR")
    if not tmp or tmp == "" then tmp = "/tmp" end
    local proc = Process { program = "pwd", working_dir = tmp }
    local out = ""
    pipe(proc, function(m)
        if m.stdout then out = out .. m.stdout end
    end)
    local finished = false
    pipe(proc.events, function(ev) if ev.finished then finished = true end end)
    wait_for("pwd finished", function() return finished end)
    assert(out:gsub("%s+$", "") == tmp:gsub("/+$", ""), "unexpected cwd: " .. out)
end

-- 6. destroying a process that ignores SIGTERM escalates to SIGKILL
do
    local lfs = require "lfs"
    local proc = Process {
        program = "/bin/sh",
        arguments = { "-c", 'trap "" TERM; echo READY; while true; do sleep 1; done' },
        autostart = false,
    }
    local out = ""
    pipe(proc, function(m) if m.stdout then out = out .. m.stdout end end)
    proc:Start()
    wait_for("trap process ready", function() return out:find("READY", 1, true) end)
    local pid = proc:Pid()
    proc:destroy()
    -- SIGTERM is ignored; the destroy timer escalates to SIGKILL after 500ms
    sleep(150)
    assert(lfs.attributes("/proc/" .. pid) ~= nil, "the child must have ignored SIGTERM")
    wait_for("killed after SIGTERM was ignored", function()
        return lfs.attributes("/proc/" .. pid) == nil
    end, 3000)
end

log.set_handler(nil)
log.info("process_edge OK")
shutdown()
