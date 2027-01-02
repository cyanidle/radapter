local os = require "os"

local results = {}

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 4000) / 10) do
        if fn() then return end
        sleep(10)
    end
    error("timed out waiting for " .. what)
end

local function run(label, opts)
    local r = { connected = false, echo = false, disconnected = false }
    results[label] = r

    local server = TcpServer {
        host = "127.0.0.1", port = 0,
        per_client = opts.per_client,
        protocol = opts.protocol, compression = opts.compression,
    }
    local client = TcpClient {
        host = "127.0.0.1", port = server:Port(),
        protocol = opts.protocol, compression = opts.compression,
        reconnect_timeout = 100,
    }

    pipe(server.events, function(ev)
        if ev.connected then r.connected = true end
        if ev.disconnected then r.disconnected = true end
    end)

    if opts.per_client then
        pipe(server, function(wrapped)
            for id, payload in pairs(wrapped) do return { [id] = payload } end
        end, server)
    else
        pipe(server, function(payload) return payload end, server)
    end

    local echo_promise = match_msg(client, function(msg)
        if msg.n == 42 and msg.nested and msg.nested.flag == true and msg.list[2] == "b" then
            r.echo = true
            return true
        end
        return false
    end)

    match_msg(client.events, function(ev) return ev.state == "ConnectedState" end):await()
    client { n = 42, nested = { flag = true }, list = { "a", "b", "c" } }
    echo_promise:await()
    client:destroy()
    match_msg(server.events, function(ev) return ev.disconnected end):await()
    server:destroy()
end

local function run_fanout()
    local r = { broadcast = 0, direct = 0, keyed = 0 }
    results.fanout = r

    local server = TcpServer { host = "127.0.0.1", port = 0, per_client = true }
    local port = server:Port()
    local ids = {}
    pipe(server.events, function(ev)
        if ev.connected then ids[#ids + 1] = ev.connected end
    end)
    pipe(server, function(wrapped)
        for id, payload in pairs(wrapped) do
            r.keyed = r.keyed + 1
            r.keyed_id = id
            r.keyed_from = payload.from
        end
    end)
    local a = TcpClient { host = "127.0.0.1", port = port, reconnect_timeout = 100 }
    local b = TcpClient { host = "127.0.0.1", port = port, reconnect_timeout = 100 }
    local function watch(client)
        pipe(client, function(msg)
            if msg.hello then r.broadcast = r.broadcast + 1 end
            if msg.direct then r.direct = r.direct + 1 end
        end)
    end
    watch(a)
    watch(b)

    local a_up = match_msg(a.events, function(ev) return ev.state == "ConnectedState" end)
    local b_up = match_msg(b.events, function(ev) return ev.state == "ConnectedState" end)
    a_up:await()
    b_up:await()
    wait_for("two client connections", function() return #ids == 2 end)

    server { hello = true }
    wait_for("broadcast to both clients", function() return r.broadcast == 2 end)

    server { [ids[1]] = { direct = true } }
    wait_for("targeted send to one client", function() return r.direct == 1 end)

    b { from = "b" }
    wait_for("keyed inbound message", function() return r.keyed == 1 end)
    assert(r.keyed_from == "b", "server should receive the payload b sent")
    local known = false
    for _, id in ipairs(ids) do
        if id == r.keyed_id then known = true end
    end
    assert(known, "inbound should be keyed by a connected client id")

    a:destroy()
    b:destroy()
    server:destroy()
end

local function run_reconnect()
    local r = { roundtrip = false }
    results.reconnect = r

    local port = 17321
    local client = TcpClient { host = "127.0.0.1", port = port, reconnect_timeout = 20 }
    sleep(100)
    local server = TcpServer { host = "127.0.0.1", port = port }

    match_msg(client.events, function(ev) return ev.state == "ConnectedState" end):await()
    local got = match_msg(server, function(msg) return msg.ping == 1 end)
    client { ping = 1 }
    got:await()
    r.roundtrip = true

    client:destroy()
    server:destroy()
end

local function run_large()
    local r = { bytes = 0 }
    results.large = r

    local server = TcpServer { host = "127.0.0.1", port = 0 }
    pipe(server, function(payload) return payload end, server)
    local client = TcpClient { host = "127.0.0.1", port = server:Port(), reconnect_timeout = 100 }
    local big = string.rep("x", 300000)
    local got = match_msg(client, function(msg) return type(msg.blob) == "string" and #msg.blob == #big end)
    match_msg(client.events, function(ev) return ev.state == "ConnectedState" end):await()
    client { blob = big }
    r.bytes = #got:await().blob

    client:destroy()
    server:destroy()
end

local p1 = spawn(run, "perclient_json", { per_client = true })
local p2 = spawn(run, "broadcast_msgpack_zlib", { per_client = false, protocol = "msgpack", compression = "zlib" })
local p3 = spawn(run, "broadcast_msgpack_zstd", { per_client = false, protocol = "msgpack", compression = "zstd" })
local p4 = spawn(run, "broadcast_msgpack_lz4", { per_client = false, protocol = "msgpack", compression = "lz4" })
local p5 = spawn(run_fanout)
local p6 = spawn(run_reconnect)
local p7 = spawn(run_large)

after(8000, function()
    log.error("TCP test timed out")
    os.exit(1)
end)

p1:await()
p2:await()
p3:await()
p4:await()
p5:await()
p6:await()
p7:await()

for label, r in pairs(results) do
    if r.connected ~= nil then
        assert(r.connected, label .. ": server should report a connection")
        assert(r.echo, label .. ": client should receive its echoed payload")
        assert(r.disconnected, label .. ": server should report the disconnect")
    end
end
assert(results.fanout.broadcast == 2, "broadcast should reach both clients")
assert(results.fanout.direct == 1, "targeted send should reach exactly one client")
assert(results.reconnect.roundtrip, "client should reconnect once the server appears")
assert(results.large.bytes == 300000, "a frame larger than the read window should survive")

local held = TcpServer { host = "127.0.0.1", port = 0 }
local held_port = held:Port()
local ok, err = pcall(function() return TcpServer { host = "127.0.0.1", port = held_port } end)
assert(not ok, "binding a taken port must raise: " .. tostring(err))
assert(tostring(err):match("address already in use"), "bind error should name the failure: " .. tostring(err))
held:destroy()
ok, err = pcall(function() return TcpServer { host = "127.0.0.1", port = 70000 } end)
assert(not ok and tostring(err):match("port out of range"), "port out of range must raise: " .. tostring(err))
ok, err = pcall(function() return TcpClient { host = "no-such-host.invalid", port = 1 } end)
assert(not ok, "an unresolvable host must raise")
log.info("TCP test OK")
shutdown()
