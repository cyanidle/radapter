-- MqttClient against tests/mocks/mqtt_broker.py, a mosquitto daemon on a
-- generated config (anonymous access allowed, a user "ok" so a wrong user is
-- refused): connect and publish/subscribe both ways, json/text/bytes payloads
-- with per-topic overrides, wildcard filters and subscription handlers, QoS
-- 0/1/2, retained messages, will delivery on an aborted connection, resubscribe
-- after a broker restart, the promise/callback method forms and the
-- config/argument error paths. Self-checking; skipped when mosquitto is not
-- installed.

local PY = require("mocks.tools").python_with({ "mosquitto", "mosquitto_passwd" })
if not PY then
    log.info("mqtt SKIPPED (mosquitto is not installed)")
    shutdown()
    return
end

local PORT = 18830
local mock = SCRIPT_DIR .. "/mocks/mqtt_broker.py"
local URL = "tcp://127.0.0.1:" .. PORT

local server = Process { program = PY, arguments = { mock, tostring(PORT) } }
local ready = match_msg(server, function(m)
    return m.stdout and m.stdout:find("READY", 1, true)
end):await()
assert(ready, "the mqtt broker did not start")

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

-- json payloads, wildcard subscription, per-subscription handler
local handler_calls = {}
local c = MqttClient {
    url = URL,
    format = "json",
    reconnect_timeout = 100,
    subs = {
        ["test/+/temp"] = { qos = 1 },
        ["test/events/#"] = { qos = 1, handler = function(p) handler_calls[#handler_calls + 1] = p end },
    },
}
connected(c)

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

-- QoS 2 publish and subscribe
assert(c:Subscribe("q2/topic", 2):await() == 2)
local got_q2 = match_msg(c, function(m) return m["q2/topic"] ~= nil end)
assert(c:Publish("q2/topic", { exact = true }, { qos = 2 }):await() == true)
local q2 = got_q2:await()
assert(q2["q2/topic"].exact == true, "qos2 roundtrip: " .. json_encode(q2))

-- text and bytes payloads with per-topic format overrides
local t = MqttClient {
    url = URL,
    format = "text",
    subs = { ["raw/#"] = { qos = 1, format = "bytes" }, ["txt"] = { qos = 1 } },
    pubs = { ["raw/bin"] = { qos = 1, format = "bytes" } },
}
connected(t)

local got_txt = match_msg(t, function(m) return m["txt"] ~= nil end)
t { txt = "ON" }
local tm = got_txt:await()
assert(tm["txt"] == "ON", "text roundtrip: " .. tostring(tm["txt"]))

local got_bin = match_msg(t, function(m) return m["raw/bin"] ~= nil end)
t { ["raw/bin"] = bytes { 1, 2, 3, 255 } }
local bm = got_bin:await()
assert(type(bm["raw/bin"]) == "userdata" and #tostring(bm["raw/bin"]) > 0,
    "bytes roundtrip: " .. tostring(bm["raw/bin"]))

-- Publish's own format override beats the worker's default
local j = MqttClient { url = URL, format = "json" }
connected(j)
local got_raw = match_msg(t, function(m) return m["raw/str"] ~= nil end)
assert(j:Publish("raw/str", "HELLO", { format = "text", qos = 1 }):await() == true)
local rs = got_raw:await()
assert(type(rs["raw/str"]) == "userdata", "Publish format override: " .. tostring(rs["raw/str"]))

-- retained message delivered to a late subscriber
local pub = MqttClient { url = URL, format = "json", reconnect_timeout = 100 }
connected(pub)
assert(pub:Publish("ret/one", { v = 7 }, { qos = 1, retain = true }):await() == true)
local late = MqttClient { url = URL, format = "json", subs = { ["ret/#"] = { qos = 1 } } }
local got_ret = match_msg(late, function(m) return m["ret/one"] ~= nil end)
connected(late)
local rm = got_ret:await()
assert(rm["ret/one"].v == 7, "retained: " .. json_encode(rm))

-- MQTT 5 client against the same broker
local v5 = MqttClient { url = URL, version = "5", format = "json", subs = { ["v5/+"] = { qos = 1 } } }
connected(v5)
local got_v5 = match_msg(v5, function(m) return m["v5/a"] ~= nil end)
assert(v5:Publish("v5/a", { x = 1 }, { qos = 1 }):await() == true)
local m5 = got_v5:await()
assert(m5["v5/a"].x == 1, "v5 roundtrip: " .. json_encode(m5))

-- dynamic Subscribe/Unsubscribe and the callback forms
local dyn = MqttClient { url = URL, format = "json", reconnect_timeout = 100 }
local seen = {}
pipe(dyn, function(m) seen[#seen + 1] = m end)
connected(dyn)
assert(dyn:Subscribe("dyn/+", 1):await() == 1)
local got_dyn = match_msg(dyn, function(m) return m["dyn/x"] ~= nil end)
assert(dyn:Publish("dyn/x", { n = 1 }, { qos = 0 }):await() == true)
local dm = got_dyn:await()
assert(dm["dyn/x"].n == 1, "dynamic subscription: " .. json_encode(dm))
assert(dyn:Unsubscribe("dyn/+"):await() == true)
dyn:Publish("dyn/x", { n = 2 })
sleep(200)
assert(#seen == 1, "unsubscribe must stop delivery")

local cb_res, cb_err
dyn:Publish("dyn/cb", { ok = true }, { qos = 1 }, function(res, err) cb_res = res; cb_err = err end)
wait_for("publish callback", function() return cb_res == true and cb_err == nil end)
local sub_cb
dyn:Subscribe("dyn/sub", 1, function(granted) sub_cb = granted end)
wait_for("subscribe callback", function() return sub_cb == 1 end)

-- will: the broker publishes it when a connection dies without DISCONNECT.
-- The will client is a child radapter process killed outright, so the
-- connection drops at once; leaving it to a keepalive timeout would race the
-- broker's keepalive scan (mosquitto 2.0.x scans every 5 s) against the
-- client's own PINGREQ once the loop is free to run again.
local watcher = MqttClient { url = URL, format = "text" }
connected(watcher)
local got_will = match_msg(watcher, function(m) return m["status/dead"] ~= nil end)
assert(with_timeout(3000, watcher:Subscribe("status/dead", 1)):await() == 1)
local dead = Process {
    program = app_info().executable,
    merge_stderr = true,
    arguments = { "-e", string.format([[
        local w = MqttClient { url = %q, format = "json",
            will = { topic = "status/dead", payload = "offline", qos = 1 } }
        match_msg(w.events, function(e) return e.state == "ConnectedState" end):await()
        log.info("WILLCLIENT READY")
    ]], URL) },
}
local dead_ready, dead_err = with_timeout(3000, match_msg(dead, function(m)
    return m.stdout and m.stdout:find("WILLCLIENT READY", 1, true)
end)):await()
assert(dead_ready, "the will client did not connect: " .. tostring(dead_err))
dead:Kill()
local wm, werr = with_timeout(3000, got_will):await()
assert(wm ~= nil and wm["status/dead"] == "offline",
    "will: " .. tostring(werr or tostring(wm and wm["status/dead"])))

-- reconnect after the broker restarts, and the subscriptions come back
local rc = MqttClient { url = URL, format = "json", reconnect_timeout = 100,
    subs = { ["re/#"] = { qos = 1 } } }
local rc_msgs = {}
pipe(rc, function(m) rc_msgs[#rc_msgs + 1] = m end)
connected(rc)
local down = match_msg(rc.events, function(e) return e.state == "UnconnectedState" end)
local up = match_msg(rc.events, function(e) return e.state == "ConnectedState" end)
server:Terminate()
down:await()
server = Process { program = PY, arguments = { mock, tostring(PORT) } }
ready = match_msg(server, function(m)
    return m.stdout and m.stdout:find("READY", 1, true)
end):await()
assert(ready, "the mqtt broker did not restart")
up:await()
wait_for("resubscribe after reconnect", function()
    pub { ["re/x"] = { alive = true } }
    for _, m in ipairs(rc_msgs) do
        if m["re/x"] and m["re/x"].alive then return true end
    end
    return false
end, 3000)

-- not connected: the promise rejects instead of hanging
local off = MqttClient { url = "tcp://127.0.0.1:1", reconnect_timeout = 60000 }
local pr, pe = off:Publish("x", { a = 1 }):await()
assert(pr == nil and tostring(pe):find("not connected", 1, true), "not connected: " .. tostring(pe))

-- broker refusal: the client logs it and retries with the backoff delay
local logs = {}
log.set_handler(function(msg) logs[#logs + 1] = tostring(msg.msg) end)
local refused = MqttClient { url = URL, username = "deny", password = "x", reconnect_timeout = 100 }
wait_for("broker refusal retried", function()
    local count = 0
    for _, line in ipairs(logs) do
        if line:find("refused the connection", 1, true) then count = count + 1 end
    end
    return count >= 2
end)
assert(refused)

-- config and argument validation
assert(not pcall(function() return MqttClient { url = "ws://127.0.0.1:1" } end), "bad scheme")
assert(not pcall(function() return MqttClient { url = "tcp://" } end), "missing host")
assert(not pcall(function() return MqttClient { url = "ssl://127.0.0.1:8883" } end), "ssl needs tls")
assert(not pcall(function() return MqttClient { url = URL, tls = { ca_file = "ca.pem" } } end), "tls on tcp")
assert(not pcall(function() return MqttClient { url = URL, format = "yaml" } end), "bad format")
assert(not pcall(function() return MqttClient { url = URL, version = "3.1" } end), "bad version")
assert(not pcall(function() return MqttClient { url = URL, keep_alive = 1 } end), "bad keep_alive")
assert(not pcall(function() return MqttClient { url = URL, subs = { ["a/#/b"] = { qos = 1 } } } end), "bad filter")
assert(not pcall(function() return MqttClient { url = URL, subs = { ["a/b"] = { qos = 5 } } } end), "bad sub qos")
assert(not pcall(function() return MqttClient { url = URL, will = { topic = "a/+" } } end), "bad will topic")
assert(not pcall(function() return MqttClient { url = URL, password = "x" } end), "password only")

local wc = MqttClient { url = URL, format = "json" }
connected(wc)
assert(not pcall(function() wc "bare string" end), "OnMsg expects a map")
assert(not pcall(function() wc:Publish("a/+/b", 1) end), "wildcard publish topic raises")
assert(not pcall(function() wc:Publish("a/b", 1, { bogus = 1 }) end), "unknown publish option raises")
assert(not pcall(function() wc:Publish("a/b") end), "Publish needs a payload")
local ok_pub, err_pub = wc:Publish("a/b", { x = 1 }):await()
assert(ok_pub == true and err_pub == nil, "publish after connect: " .. tostring(err_pub))

log.info("MqttClient test OK")
shutdown()
