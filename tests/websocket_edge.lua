-- Websocket worker edge cases: config validation (url, host/port binding, TLS
-- files), connect failures and reconnects, messages queued while connecting,
-- per-client routing and the origin option.

local os = require "os"

after(20000, function()
    log.error("websocket_edge test timed out")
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

-- 1. invalid urls and TLS configuration
expect_error(function() return WebsocketClient { url = "http://127.0.0.1:1" } end,
    "websocket url must start with ws:// or wss://")
expect_error(function() return WebsocketClient { url = "ws://" } end,
    "websocket url has no host")
expect_error(function()
    return WebsocketServer { port = 18260, host = "127.0.0.1",
        cert_file = "/no-such-cert.pem", key_file = "/no-such-key.pem" }
end, "cannot read certificate file")
expect_error(function()
    return WebsocketClient { url = "wss://127.0.0.1:18260",
        cert_file = "/no-such-cert.pem", key_file = "/no-such-key.pem" }
end, "cannot read certificate file")

-- 2. a port that is already bound is reported
do
    local srv = WebsocketServer { port = 18261, host = "127.0.0.1" }
    expect_error(function() return WebsocketServer { port = 18261, host = "127.0.0.1" } end,
        "could not listen on")
    srv:destroy()
    sleep(200)
end

-- 3. a client with no server logs the failure, reports UnconnectedState and
--    keeps retrying until destroyed
do
    local states = {}
    local c = WebsocketClient { url = "ws://127.0.0.1:1", reconnect_timeout = 30 }
    pipe(c.events, function(ev)
        if ev.state then states[#states + 1] = ev.state end
    end)
    wait_for("connect failure logged", function()
        return logs_contain("connection to ws://127.0.0.1:1 failed")
    end)
    wait_for("unconnected state", function() return #states >= 2 end)
    for _, s in ipairs(states) do
        assert(s == "UnconnectedState", "unexpected state: " .. tostring(s))
    end
    c:destroy()
    sleep(100)
end

-- 4. a message sent while still connecting is delivered once connected;
--    destroying the server disconnects the client
do
    local PORT = 18262
    local URL = "ws://127.0.0.1:" .. PORT
    local srv = WebsocketServer { port = PORT, host = "127.0.0.1" }
    local received = {}
    pipe(srv, function(msg) received[#received + 1] = msg end)
    local connected = false
    local dropped = false
    local c = WebsocketClient { url = URL, reconnect_timeout = 50 }
    local got = {}
    pipe(c, function(msg) got[#got + 1] = msg end)
    pipe(c.events, function(ev)
        if ev.state == "ConnectedState" then connected = true end
        if ev.state == "UnconnectedState" then dropped = true end
    end)
    c { early = "queued" }
    wait_for("client connected", function() return connected end)
    wait_for("queued message delivered", function() return #received >= 1 end)
    assert(received[1].early == "queued", "unexpected message: " .. json_encode(received[1]))
    srv { reply = 1 }
    wait_for("reply received", function() return #got >= 1 end)
    assert(got[1].reply == 1, "unexpected reply: " .. json_encode(got[1]))

    srv:destroy()
    wait_for("client sees the disconnect", function() return dropped end)
    assert(logs_contain("disconnected from " .. URL), "disconnect must be logged")
    c:destroy()
end

-- 5. per-client routing: responses are addressed to the sender, while an
--    unknown key falls back to a broadcast
do
    local PORT = 18263
    local srv = WebsocketServer { port = PORT, host = "127.0.0.1", per_client = true }
    pipe(srv, function(wrapped)
        for id, payload in pairs(wrapped) do
            return { [id] = { echo = payload } }
        end
    end, srv)
    local c1 = WebsocketClient { url = "ws://127.0.0.1:" .. PORT }
    local c2 = WebsocketClient { url = "ws://127.0.0.1:" .. PORT }
    local g1, g2 = {}, {}
    pipe(c1, function(m) g1[#g1 + 1] = m end)
    pipe(c2, function(m) g2[#g2 + 1] = m end)
    local peers = 0
    pipe(srv.events, function(ev) if ev.connected then peers = peers + 1 end end)
    wait_for("both clients connected", function() return peers >= 2 end)
    -- wait until both are connected by a broadcast
    srv { hello = true }
    wait_for("both clients get the broadcast", function()
        return #g1 >= 1 and #g2 >= 1
    end)
    assert(g1[1].hello == true and g2[1].hello == true, "broadcast payload")
    -- a targeted reply from client 1 must not reach client 2
    g1, g2 = {}, {}
    c1 { only = "one" }
    wait_for("client 1 gets its echo", function() return #g1 >= 1 end)
    sleep(100)
    assert(#g2 == 0, "a targeted reply must not reach the other client: " .. json_encode(g2))
    assert(g1[1].echo.only == "one", "targeted echo: " .. json_encode(g1[1]))
    -- an unknown peer key falls back to a broadcast of the raw message
    srv { nobody = { x = 1 } }
    wait_for("unknown key broadcast", function() return #g2 >= 1 end)
    assert(g2[1].nobody and g2[1].nobody.x == 1, "fallback broadcast: " .. json_encode(g2[1]))
    c1:destroy()
    c2:destroy()
    srv:destroy()
    sleep(200)
end

-- 6. a custom origin on both ends still connects
do
    local PORT = 18264
    local srv = WebsocketServer { port = PORT, host = "127.0.0.1", origin = "my-origin" }
    local c = WebsocketClient { url = "ws://127.0.0.1:" .. PORT, origin = "my-origin" }
    local connected, received = false, {}
    pipe(c.events, function(ev) if ev.state == "ConnectedState" then connected = true end end)
    pipe(c, function(m) received[#received + 1] = m end)
    wait_for("origin client connected", function() return connected end)
    srv { pong = 1 }
    wait_for("origin message received", function() return #received >= 1 end)
    assert(received[1].pong == 1)
    c:destroy()
    srv:destroy()
end

-- 7. a wss:// server and client with a self-signed certificate round-trip
do
    local probe = Process { program = "openssl", arguments = { "version" }, autostart = false }
    local have_openssl = nil
    pipe(probe.events, function(ev)
        if ev.finished then have_openssl = ev.exit_code == 0 end
        if ev.error then have_openssl = false end
    end)
    probe:Start()
    wait_for("openssl probe", function() return have_openssl ~= nil end, 3000)
    if not have_openssl then
        log.info("websocket wss check skipped (no openssl binary)")
    else
        local cert = os.tmpname()
        local key = os.tmpname()
        local gen = Process {
            program = "openssl",
            arguments = { "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                "-keyout", key, "-out", cert, "-days", "1", "-subj", "/CN=localhost" },
            merge_stderr = true,
            autostart = false,
        }
        local done, gen_ok = false, false
        pipe(gen.events, function(ev)
            if ev.finished then
                done = true
                gen_ok = ev.exit_code == 0
            end
            if ev.error then done = true end
        end)
        gen:Start()
        wait_for("certificate generated", function() return done end, 10000)
        assert(gen_ok, "openssl req failed")
        local PORT = 18265
        local srv = WebsocketServer { port = PORT, host = "127.0.0.1",
            cert_file = cert, key_file = key }
        local c = WebsocketClient { url = "wss://127.0.0.1:" .. PORT }
        local connected, received = false, {}
        pipe(c.events, function(ev)
            if ev.state == "ConnectedState" then connected = true end
        end)
        pipe(c, function(m) received[#received + 1] = m end)
        wait_for("wss client connected", function() return connected end, 8000)
        srv { secure = true }
        wait_for("wss message", function() return #received >= 1 end)
        assert(received[1].secure == true, "unexpected wss message: " .. json_encode(received[1]))
        c:destroy()
        srv:destroy()
        os.remove(cert)
        os.remove(key)
    end
end

log.set_handler(nil)
log.info("websocket_edge OK")
shutdown()
