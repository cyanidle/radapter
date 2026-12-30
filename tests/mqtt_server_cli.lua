-- MqttServer against the mosquitto command-line clients (mosquitto_pub and
-- mosquitto_sub): publish/subscribe at QoS 0/1/2, wildcard filters, retained
-- messages and their deletion, the will message on a killed connection, MQTT 5
-- and the authentication refusal. Skipped when mosquitto-clients are not
-- installed.

local PY = require("mocks.tools").python_with({ "mosquitto_pub", "mosquitto_sub" })
if not PY then
    log.info("mqtt_server_cli SKIPPED (mosquitto_pub/mosquitto_sub are not installed)")
    shutdown()
    return
end

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 4000) / 20) do
        local ok, res = pcall(fn)
        if ok and res then return res end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local PORT = 18880
local USER, PASS = "ok", "secret"
local server = MqttServer { port = PORT, format = "text", users = { [USER] = PASS } }

local function args(extra, creds)
    local a = { "-h", "127.0.0.1", "-p", tostring(PORT) }
    if creds ~= false then
        a[#a + 1] = "-u"
        a[#a + 1] = USER
        a[#a + 1] = "-P"
        a[#a + 1] = PASS
    end
    for _, v in ipairs(extra) do a[#a + 1] = v end
    return a
end

local function start_sub(extra)
    local proc = Process {
        program = "mosquitto_sub",
        arguments = args(extra),
        merge_stderr = true,
    }
    local chunks = {}
    local finished = nil
    pipe(proc, function(m)
        if m.stdout then chunks[#chunks + 1] = m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then finished = ev end
    end)
    local sub = { proc = proc }
    function sub.finished() return finished end
    function sub.output() return table.concat(chunks) end
    return sub
end

local function await_finish(sub, ms)
    wait_for("subscriber exit", function() return sub.finished() ~= nil end, ms or 6000)
    return sub.finished().exit_code, sub.output()
end

local function run_pub(extra, creds)
    local proc = Process {
        program = "mosquitto_pub",
        arguments = args(extra, creds),
        merge_stderr = true,
    }
    local chunks = {}
    local finished = nil
    pipe(proc, function(m)
        if m.stdout then chunks[#chunks + 1] = m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then finished = ev end
    end)
    wait_for("publisher exit", function() return finished ~= nil end, 5000)
    return finished.exit_code, table.concat(chunks)
end

-- The subscriber is ready only after its SUBACK, which it prints buffered at
-- exit, so publish until it exits instead of sleeping before the first publish.
local function publish_until_done(sub, extra, ms)
    wait_for("message delivered", function()
        if sub.finished() then return true end
        local rc, err = run_pub(extra)
        assert(rc == 0, "publish failed: " .. err)
        return sub.finished() ~= nil
    end, ms or 5000)
    return sub.finished().exit_code, sub.output()
end

-- QoS 0/1/2 roundtrip
for q = 0, 2 do
    local msg = "qos" .. q
    local sub = start_sub({ "-t", "cli/a", "-q", tostring(q), "-C", "1", "-W", "5", "-F", "%q|%p" })
    local code, out = publish_until_done(sub, { "-t", "cli/a", "-m", msg, "-q", tostring(q) })
    assert(code == 0, "subscriber failed (" .. tostring(code) .. "): " .. out)
    assert(out:find(q .. "|" .. msg, 1, true), "qos" .. q .. " message lost: " .. out)
end

-- wildcard filters
local wild = start_sub({ "-t", "cli/+/x", "-q", "1", "-C", "1", "-W", "5", "-F", "%p" })
local code, out = publish_until_done(wild, { "-t", "cli/mid/x", "-m", "wild", "-q", "1" })
assert(code == 0 and out:find("wild", 1, true), "wildcard delivery: " .. out)

-- retained message delivered with the retain flag, then cleared by an empty
-- retained publish
local rc, err = run_pub({ "-t", "cli/ret", "-m", "keep", "-q", "1", "-r" })
assert(rc == 0, "retained publish failed: " .. err)
local ret = start_sub({ "-t", "cli/ret", "-q", "1", "-C", "1", "-W", "5", "-F", "%r|%p" })
code, out = await_finish(ret)
assert(code == 0 and out:find("1|keep", 1, true), "retained delivery: " .. out)
rc, err = run_pub({ "-t", "cli/ret", "-n", "-q", "1", "-r" })
assert(rc == 0, "retained clear failed: " .. err)
local cleared = start_sub({ "-t", "cli/ret", "-q", "1", "-C", "1", "-W", "1" })
code, out = await_finish(cleared, 5000)
assert(code == 27 and not out:find("keep", 1, true), "cleared retained message delivered: " .. out)

-- MQTT 5 subscriber, and cross-version delivery in both directions
local v5 = start_sub({ "-V", "mqttv5", "-t", "cli/v5", "-q", "1", "-C", "1", "-W", "5", "-F", "%p" })
code, out = publish_until_done(v5, { "-t", "cli/v5", "-m", "to-v5", "-q", "1" })
assert(code == 0 and out:find("to-v5", 1, true), "3.1.1 -> 5 delivery: " .. out)
local v311 = start_sub({ "-t", "cli/fromv5", "-q", "1", "-C", "1", "-W", "5", "-F", "%p" })
code, out = publish_until_done(v311, { "-V", "mqttv5", "-t", "cli/fromv5", "-m", "from-v5", "-q", "1" })
assert(code == 0 and out:find("from-v5", 1, true), "5 -> 3.1.1 delivery: " .. out)

-- will: kill the client abruptly (no DISCONNECT) and the broker publishes its
-- will to the watching subscriber
local watcher = MqttClient { url = "tcp://127.0.0.1:" .. PORT, format = "text", username = USER, password = PASS }
match_msg(watcher.events, function(ev) return ev.state == "ConnectedState" end):await()
assert(watcher:Subscribe("cli/will", 1):await() == 1)
local got_will = match_msg(watcher, function(m) return m["cli/will"] ~= nil end)
local connected = match_msg(server.events, function(ev) return ev.connected == "willclient" end)
local dead = Process {
    program = "mosquitto_sub",
    arguments = args({
        "-i", "willclient", "-t", "cli/none",
        "--will-topic", "cli/will", "--will-payload", "bye", "--will-qos", "1",
    }),
    merge_stderr = true,
}
connected:await()
dead:Kill()
local wm = got_will:await()
assert(wm["cli/will"] == "bye", "will delivery: " .. json_encode(wm))

-- authentication: no credentials and a wrong password are refused
rc, err = run_pub({ "-t", "cli/x", "-m", "x" }, false)
assert(rc ~= 0 and err:find("refused", 1, true), "anonymous must be refused: " .. err)
rc, err = run_pub({ "-t", "cli/x", "-m", "x", "-u", USER, "-P", "wrong" })
assert(rc ~= 0 and err:find("refused", 1, true), "wrong password must be refused: " .. err)

log.info("MqttServer mosquitto-clients test OK")
shutdown()
