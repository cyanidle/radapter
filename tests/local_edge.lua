-- Local IPC edge cases: bind failure, a client retrying until the server
-- appears, reconnecting after the server goes away, and a malformed frame from
-- a raw client.

local os = require "os"

after(15000, function()
    log.error("local_edge test timed out")
    os.exit(1)
end)

local function expect_error(fn, what)
    local ok, err = pcall(fn)
    assert(not ok, "'" .. what .. "' must raise")
    assert(tostring(err):find(what, 1, true), "unexpected error: " .. tostring(err))
end

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local logged = {}
log.set_handler(function(m)
    logged[#logged + 1] = tostring(m.category) .. "|" .. tostring(m.msg)
end)

local function logs_contain(needle)
    for _, line in ipairs(logged) do
        if line:find(needle, 1, true) then return true end
    end
    return false
end

-- 1. a socket path that cannot be bound
expect_error(function() return LocalServer { socket = "/no-such-dir-local-edge/sock" } end,
    "could not listen on local socket")

-- 2. a client with no server retries, reports UnconnectedState, and destroy stops it
do
    local c = LocalClient { socket = "local_edge_missing_" .. next_id(), reconnect_timeout = 30 }
    local lost = 0
    pipe(c.events, function(ev)
        if ev.state == "UnconnectedState" then lost = lost + 1 end
    end)
    wait_for("unconnected state", function() return lost >= 2 end)
    assert(logs_contain("connect error"), "connect failure must be logged")
    c:destroy()
    sleep(100)
end

-- 3. a client started before its server connects once the server appears, and
--    reconnects after the server is destroyed and recreated
do
    local sock = "local_edge_" .. next_id()
    local connected = 0
    local dropped = 0
    local c = LocalClient { socket = sock, reconnect_timeout = 30 }
    local got = {}
    pipe(c, function(msg) got[#got + 1] = msg end)
    pipe(c.events, function(ev)
        if ev.state == "ConnectedState" then connected = connected + 1 end
        if ev.state == "UnconnectedState" then dropped = dropped + 1 end
    end)
    sleep(80)
    assert(connected == 0, "the client must not be connected before the server exists")
    local srv = LocalServer { socket = sock }
    pipe(srv, function(msg) return msg end, srv)
    wait_for("late connect", function() return connected >= 1 end)
    c { hello = 1 }
    wait_for("echo", function() return #got >= 1 end)
    assert(got[1].hello == 1, "unexpected echo: " .. tostring(got[1].hello))
    srv:destroy()
    wait_for("disconnect", function() return dropped >= 1 end)
    local srv2 = LocalServer { socket = sock }
    pipe(srv2, function(msg) return msg end, srv2)
    wait_for("reconnect", function() return connected >= 2 end)
    c { hello = 2 }
    wait_for("echo after reconnect", function() return #got >= 2 end)
    c:destroy()
    srv2:destroy()
end

-- 4. garbage from a raw unix-socket client is reported, not fatal
do
    local sock = "local_edge_bad_" .. next_id()
    local srv = LocalServer { socket = sock }
    local tmp = os.getenv("TMPDIR")
    if not tmp or tmp == "" then tmp = "/tmp" end
    local path = tmp .. "/" .. sock
    local py = [[
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
s.sendall(b"\x00\x00\x00\x05abcde")
time.sleep(0.2)
s.close()
]]
    local proc = Process { program = "python3", arguments = { "-c", py, path } }
    local finished = false
    pipe(proc.events, function(ev) if ev.finished then finished = true end end)
    wait_for("raw client done", function() return finished end)
    wait_for("parse error logged", function() return logs_contain("receive parse error") end)
    srv:destroy()
end

log.set_handler(nil)
log.info("local_edge OK")
shutdown()
