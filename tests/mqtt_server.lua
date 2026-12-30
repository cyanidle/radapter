-- MqttServer in loopback with MqttClient (3.1.1 and 5): publish/subscribe
-- both ways, wildcard filters and subscription handlers, QoS 0/1/2, retained
-- messages and their clearing, Lua-side publish (worker call and Publish),
-- Clients() and the connect/disconnect events, authentication and max_clients
-- refusal, a payload larger than the read buffer, the message format
-- overrides and the config/argument error paths. Self-checking.

local os = require "os"

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 4000) / 20) do
        local ok, res = pcall(fn)
        if ok and res then return res end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function connected(client)
    match_msg(client.events, function(ev) return ev.state == "ConnectedState" end):await()
end

local function has(list, value)
    for _, v in ipairs(list) do
        if v == value then return true end
    end
    return false
end

local PORT = 18840
local URL = "tcp://127.0.0.1:" .. PORT

local server = MqttServer {
    port = PORT,
    format = "json",
    pubs = { ["bin/x"] = { qos = 1, format = "bytes" } },
}

-- connect event carries the client id
local got_connected = match_msg(server.events, function(ev) return ev.connected == "c1" end)
local handler_calls = {}
local c = MqttClient {
    url = URL,
    client_id = "c1",
    format = "json",
    subs = {
        ["test/+/temp"] = { qos = 1 },
        ["test/events/#"] = { qos = 1, handler = function(p) handler_calls[#handler_calls + 1] = p end },
    },
}
connected(c)
assert(got_connected:await().connected == "c1", "connect event must name the client")

local got_temp = match_msg(c, function(m) return m["test/room/temp"] ~= nil end)
assert(c:Publish("test/room/temp", { value = 21.5 }, { qos = 1 }):await() == true)
local msg = got_temp:await()
assert(msg["test/room/temp"].value == 21.5, "json roundtrip: " .. json_encode(msg))

local got_event = match_msg(c, function(m) return m["test/events/a"] ~= nil end)
c { ["test/events/a"] = { n = 1 } }
local ev = got_event:await()
assert(ev["test/events/a"].n == 1, "worker-call publish: " .. json_encode(ev))
wait_for("subscription handler", function()
    return handler_calls[1] and handler_calls[1].n == 1
end)

-- QoS 2 both ways
assert(c:Subscribe("q2/topic", 2):await() == 2)
local got_q2 = match_msg(c, function(m) return m["q2/topic"] ~= nil end)
assert(c:Publish("q2/topic", { exact = true }, { qos = 2 }):await() == true)
local q2 = got_q2:await()
assert(q2["q2/topic"].exact == true, "qos2 roundtrip: " .. json_encode(q2))

-- Lua-side publishing: worker call and the Publish method
assert(c:Subscribe("lua/#", 1):await() == 1)
local got_lua = match_msg(c, function(m) return m["lua/a"] ~= nil end)
server { ["lua/a"] = { a = 1 } }
assert(got_lua:await()["lua/a"].a == 1, "worker-call publish from Lua")
local got_pub = match_msg(c, function(m) return m["lua/b"] ~= nil end)
assert(server:Publish("lua/b", { b = 2 }):await() == true)
assert(got_pub:await()["lua/b"].b == 2, "Publish method")

-- text and bytes formats, and the server's per-topic format default
local t = MqttClient {
    url = URL,
    client_id = "text",
    format = "text",
    subs = {
        ["txt"] = { qos = 1 },
        ["bin/#"] = { qos = 1, format = "bytes" },
    },
}
connected(t)
assert(t:Subscribe("bin/#", 1):await() == 1)
local got_txt = match_msg(t, function(m) return m["txt"] ~= nil end)
t { txt = "ON" }
assert(got_txt:await()["txt"] == "ON", "text roundtrip")
local got_bin = match_msg(t, function(m) return m["bin/x"] ~= nil end)
server { ["bin/x"] = bytes { 1, 2, 3, 255 } }
local bm = got_bin:await()
assert(type(bm["bin/x"]) == "userdata", "bytes roundtrip: " .. tostring(bm["bin/x"]))

-- retained message delivered to a late subscriber, then cleared by an empty
-- payload
assert(c:Publish("ret/one", { v = 7 }, { qos = 1, retain = true }):await() == true)
local late = MqttClient { url = URL, client_id = "late", format = "json", subs = { ["ret/#"] = { qos = 1 } } }
local got_ret = match_msg(late, function(m) return m["ret/one"] ~= nil end)
connected(late)
local rm = got_ret:await()
assert(rm["ret/one"].v == 7, "retained: " .. json_encode(rm))
assert(c:Publish("ret/one", "", { qos = 1, retain = true, format = "text" }):await() == true)
local cleared = MqttClient { url = URL, client_id = "cleared", format = "json", subs = { ["ret/#"] = { qos = 1 } } }
local cleared_msgs = {}
pipe(cleared, function(m) cleared_msgs[#cleared_msgs + 1] = m end)
connected(cleared)
sleep(200)
for _, m in ipairs(cleared_msgs) do
    assert(m["ret/one"] == nil, "cleared retained message must not be delivered: " .. json_encode(m))
end

-- MQTT 5 client, including cross-version delivery to the 3.1.1 client
local v5 = MqttClient { url = URL, client_id = "v5", version = "5", format = "json", subs = { ["v5/+"] = { qos = 1 } } }
connected(v5)
assert(v5:Subscribe("v5/a", 1):await() == 1)
local got_v5 = match_msg(v5, function(m) return m["v5/a"] ~= nil end)
assert(c:Publish("v5/a", { x = 1 }, { qos = 1 }):await() == true)
assert(got_v5:await()["v5/a"].x == 1, "3.1.1 -> 5 delivery")
assert(c:Subscribe("fromv5", 1):await() == 1)
local got_fromv5 = match_msg(c, function(m) return m["fromv5"] ~= nil end)
assert(v5:Publish("fromv5", { y = 2 }, { qos = 1 }):await() == true)
assert(got_fromv5:await()["fromv5"].y == 2, "5 -> 3.1.1 delivery")

-- Clients() lists the connected client ids
local clients = server:Clients()
for _, id in ipairs { "c1", "text", "late", "v5" } do
    assert(has(clients, id), "Clients() must contain " .. id .. ": " .. json_encode(clients))
end

-- disconnect event when a client goes away
local gone = match_msg(server.events, function(ev) return ev.disconnected == "late" end)
late:destroy()
assert(gone:await().disconnected == "late", "disconnect event must name the client")

-- a payload larger than the 64 KiB read buffer arrives intact
local big = string.rep("0123456789abcdef", 20000)
assert(t:Subscribe("big", 1):await() == 1)
local got_big = match_msg(t, function(m) return m["big"] ~= nil end)
assert(t:Publish("big", big, { qos = 1 }):await() == true)
assert(got_big:await()["big"] == big, "the fragmented payload must reassemble")

-- authentication and max_clients: a wrong password and an extra client are
-- refused, the right credentials connect
local AUTH_PORT = PORT + 1
local auth_server = MqttServer { port = AUTH_PORT, format = "json", users = { ok = "pass" }, max_clients = 1 }
local auth_url = "tcp://127.0.0.1:" .. AUTH_PORT
local logs = {}
log.set_handler(function(m) logs[#logs + 1] = tostring(m.msg) end)
local good = MqttClient { url = auth_url, client_id = "good", format = "json", username = "ok", password = "pass" }
connected(good)
local refused = MqttClient {
    url = auth_url,
    client_id = "bad",
    format = "json",
    username = "ok",
    password = "wrong",
    reconnect_timeout = 60000,
}
local extra = MqttClient {
    url = auth_url,
    client_id = "extra",
    format = "json",
    username = "ok",
    password = "pass",
    reconnect_timeout = 60000,
}
wait_for("broker refusals", function()
    local count = 0
    for _, line in ipairs(logs) do
        if line:find("refused the connection", 1, true) then count = count + 1 end
    end
    return count >= 2
end)

-- config and argument validation
assert(not pcall(function() return MqttServer { port = 0 } end), "port 0")
assert(not pcall(function() return MqttServer { port = 70000 } end), "port range")
assert(not pcall(function() return MqttServer { port = PORT + 2, host = "not-an-ip" } end), "bad host")
assert(not pcall(function() return MqttServer { port = PORT + 2, pubs = { ["a/+/b"] = {} } } end), "bad pub topic")
assert(not pcall(function() return MqttServer { port = PORT + 2, pubs = { ["a/b"] = { qos = 5 } } } end), "bad pub qos")
assert(not pcall(function() return MqttServer { port = PORT + 2, format = "yaml" } end), "bad format")
assert(not pcall(function() server "bare string" end), "OnMsg expects a map")
assert(not pcall(function() server:Publish("a/b") end), "Publish needs a payload")
assert(not pcall(function() server:Publish("a/+/b", 1) end), "wildcard publish topic raises")
assert(not pcall(function() server:Publish("a/b", 1, { bogus = 1 }) end), "unknown publish option raises")
assert(not pcall(function() server:Publish("a/b", 1, { qos = 5 }) end), "bad publish qos raises")
local ok_pub, err_pub = server:Publish("lua/c", { x = 1 }):await()
assert(ok_pub == true and err_pub == nil, "publish: " .. tostring(err_pub))
local cb_res, cb_err
server:Publish("lua/cb", { ok = true }, { qos = 1 }, function(res, err) cb_res = res; cb_err = err end)
wait_for("publish callback", function() return cb_res == true and cb_err == nil end)

log.info("MqttServer test OK")
shutdown()
