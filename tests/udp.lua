local os = require "os"

local results = {}

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 4000) / 10) do
        if fn() then return end
        sleep(10)
    end
    error("timed out waiting for " .. what)
end

local function run_broadcast()
    local r = { a_echo = false, b_echo = false, peers = 0 }
    results.broadcast = r

    local server = UdpServer { host = "127.0.0.1", port = 0 }
    local port = server:Port()
    local ids = {}
    pipe(server.events, function(ev)
        if ev.connected then ids[#ids + 1] = ev.connected end
    end)
    pipe(server, function(payload) return payload end, server)
    local a = UdpClient { host = "127.0.0.1", port = port }
    local b = UdpClient { host = "127.0.0.1", port = port }

    local a_got_a = match_msg(a, function(msg) return msg.from == "a" end)
    local a_got_b = match_msg(a, function(msg) return msg.from == "b" end)
    local b_got_b = match_msg(b, function(msg) return msg.from == "b" end)

    a { from = "a", n = 1 }
    a_got_a:await()
    r.a_echo = true

    b { from = "b", n = 2 }
    a_got_b:await()
    b_got_b:await()
    r.b_echo = true

    wait_for("two known peers", function() return #ids == 2 end)
    r.peers = #ids
    r.ids = ids

    a:destroy()
    b:destroy()
    server:destroy()
end

local function run_keyed()
    local r = { echo = false, wrapped = false }
    results.keyed = r

    local server = UdpServer {
        host = "127.0.0.1", port = 0, per_client = true,
        protocol = "msgpack", compression = "zstd",
    }
    local joined = match_msg(server.events, function(ev) return ev.connected ~= nil end)
    pipe(server, function(wrapped)
        for id, payload in pairs(wrapped) do
            r.wrapped = true
            r.key = id
            return { [id] = payload }
        end
    end, server)
    local client = UdpClient {
        host = "127.0.0.1", port = server:Port(),
        protocol = "msgpack", compression = "zstd",
    }
    local echo = match_msg(client, function(msg) return msg.n == 7 and msg.tag == "z" end)
    client { n = 7, tag = "z" }
    local ev = joined:await()
    echo:await()
    r.echo = true
    r.event_id = ev.connected

    client:destroy()
    server:destroy()
end

local function run_expire()
    local r = { connected = false, disconnected = false }
    results.expire = r

    local server = UdpServer { host = "127.0.0.1", port = 0, peer_timeout = 200 }
    local joined = match_msg(server.events, function(ev) return ev.connected ~= nil end)
    local client = UdpClient { host = "127.0.0.1", port = server:Port() }
    client { ping = 1 }
    r.id = joined:await().connected
    r.connected = true
    local gone = match_msg(server.events, function(ev) return ev.disconnected ~= nil end)
    r.gone_id = gone:await().disconnected
    r.disconnected = true

    client:destroy()
    server:destroy()
end

local p1 = spawn(run_broadcast)
local p2 = spawn(run_keyed)
local p3 = spawn(run_expire)

after(8000, function()
    log.error("UDP test timed out")
    os.exit(1)
end)

p1:await()
p2:await()
p3:await()

assert(results.broadcast.a_echo, "client a should receive its own datagram back")
assert(results.broadcast.b_echo, "client b should receive the broadcast reply")
assert(results.broadcast.peers == 2, "server should report both peers")
for _, id in ipairs(results.broadcast.ids) do
    assert(id:match("^127%.0%.0%.1:%d+$"), "peer id should be ip:port, got " .. tostring(id))
end
assert(results.keyed.wrapped, "per_client server should key the inbound datagram")
assert(results.keyed.echo, "client should receive the keyed reply")
assert(results.keyed.key == results.keyed.event_id, "reply key should be the peer that joined")
assert(results.expire.connected and results.expire.disconnected, "a silent peer should be forgotten")
assert(results.expire.id == results.expire.gone_id, "the expired peer should be the one that joined")
local ok, err = pcall(function() return UdpServer { host = "127.0.0.1", port = 70000 } end)
assert(not ok and tostring(err):match("port out of range"), "port out of range must raise: " .. tostring(err))
ok, err = pcall(function() return UdpClient { host = "no-such-host.invalid", port = 1 } end)
assert(not ok, "an unresolvable host must raise")
log.info("UDP test OK")
shutdown()
