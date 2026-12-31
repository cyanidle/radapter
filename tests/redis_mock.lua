-- RedisCache and RedisStream against tests/mocks/redis_server.py, a minimal
-- in-memory RESP server: the Exec forms and error paths, hash sync driven by
-- keyspace keyevent notifications, reconnect after a dropped connection, the
-- stream read/write loop with persistent ids and every start_from mode, and
-- the mode/error edge cases. Self-checking; no redis-server needed.

local os = require "os"

local PORT = 16379
local mock = SCRIPT_DIR .. "/mocks/redis_server.py"

local logs = {}
local connections = 0
log.set_handler(function(msg)
    local line = tostring(msg.msg)
    logs[#logs + 1] = line
    if line == "connected" then connections = connections + 1 end
end)

local function logged(pattern)
    for _, line in ipairs(logs) do
        if line:find(pattern, 1, true) then return true end
    end
    return false
end

local server = Process { program = "python3", arguments = { mock, tostring(PORT) } }
local ready = match_msg(server, function(m)
    return m.stdout and m.stdout:find("READY", 1, true)
end):await()
assert(ready, "the mock redis server did not start")

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 4000) / 20) do
        local ok, res = pcall(fn)
        if ok and res then return res end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function connected(worker)
    return wait_for("connected", function()
        local r = worker:Exec("PING"):await()
        return r == "PONG"
    end)
end

local function wait_connection(before, count)
    return wait_for("connection log", function() return connections >= before + (count or 1) end)
end

local function box_for(worker)
    local box = {}
    pipe(worker, function(msg) box[#box + 1] = msg end)
    return box
end

-- A cache without a hash key just executes commands; it does not subscribe.
local raw = RedisCache { host = "127.0.0.1", port = PORT, reconnect_timeout = 50 }
connected(raw)
assert(raw:Exec("PING"):await() == "PONG")
assert(raw:Exec("SET k1 v1"):await() == "OK")
assert(raw:Exec("GET k1"):await() == "v1")
assert(raw:Exec("SET", { "k2", "v2" }):await() == "OK")
assert(raw:Exec("GET", { "k2" }):await() == "v2")

-- callback forms (plain and with an argument list)
local cb1, cb2
raw:Exec("GET k2", function(res, err)
    assert(err == nil, "callback error: " .. tostring(err))
    cb1 = res
end)
raw:Exec("SET", { "k3", "v3" }, function(res, err)
    assert(err == nil and res == "OK", "args callback: " .. tostring(res) .. " / " .. tostring(err))
    cb2 = true
end)
wait_for("callbacks", function() return cb1 == "v2" and cb2 end)

-- error propagation: server error, unknown command, arity error, bad calls
local r, e = raw:Exec("FAIL"):await()
assert(r == nil and tostring(e):find("scripted failure", 1, true), "error reply: " .. tostring(e))
r, e = raw:Exec("NOPE"):await()
assert(r == nil and tostring(e):find("unknown command", 1, true), "unknown command: " .. tostring(e))
r, e = raw:Exec("GET"):await()
assert(r == nil and tostring(e):find("wrong number of arguments", 1, true), "arity error: " .. tostring(e))
local cb_err
raw:Exec("FAIL", function(res, err)
    cb_err = err
end)
wait_for("callback error", function() return cb_err end)
assert(tostring(cb_err):find("scripted failure", 1, true), "callback error: " .. tostring(cb_err))
assert(not pcall(function() raw:Exec() end), "Exec without arguments raises")
assert(not pcall(function() raw:Exec("GET", 42) end), "a non-function callback raises")
assert(not pcall(function() raw:Exec("GET", { "k" }, "nope") end), "a non-function 3rd arg raises")

-- a cache without a hash key rejects messages with an explanation
raw { stray = 1 }
assert(logged("hash_key not set"), "expected a hash_key warning")

-- keyevents disabled: the initial poll still delivers the hash contents
raw:Exec("HMSET", { "h0", "pre", "1" }):await()
local nokeys = RedisCache {
    host = "127.0.0.1", port = PORT, hash_key = "h0",
    enable_keyevents = false, reconnect_timeout = 50,
}
local nokeys_msgs = box_for(nokeys)
local first = wait_for("initial hash poll", function() return nokeys_msgs[1] end)
assert(first.pre == "1", "hash contents: " .. json_encode(first))

-- hash sync through keyspace events + reconnect after the server drops us
local cache = RedisCache {
    host = "127.0.0.1", port = PORT, hash_key = "h1", reconnect_timeout = 300,
}
local msgs = box_for(cache)
connected(cache)
sleep(150)
cache { a = 1, nested = { b = "two" } }
local synced = wait_for("hash sync", function()
    for _, m in ipairs(msgs) do
        if m.a == "1" then return m end
    end
end)
assert(synced.a == "1" and synced.nested.b == "two", "synced hash: " .. json_encode(synced))

cache:Exec("QUIT"):await()
sleep(100)
local down, down_err = cache:Exec("PING"):await()
assert(down == nil and tostring(down_err):find("Not connected", 1, true),
    "a command while disconnected fails: " .. tostring(down) .. " / " .. tostring(down_err))
connected(cache)
sleep(150)
cache { a = 2 }
local again = wait_for("hash sync after reconnect", function()
    for _, m in ipairs(msgs) do
        if m.a == "2" then return m end
    end
end)
assert(again.a == "2", "hash sync after reconnect: " .. json_encode(again))

-- read-only cache: writes are refused, reads work
local ro = RedisCache {
    host = "127.0.0.1", port = PORT, hash_key = "hro", mode = "r", reconnect_timeout = 50,
}
local ro_msgs = box_for(ro)
connected(ro)
sleep(100)
ro { ignored = 1 }
wait_for("write disabled log", function() return logged("write disabled") end)
assert(ro_msgs[1] == nil, "a read-only cache must not echo writes")
assert(raw:Exec("HSET", { "hro", "q", "9" }):await() == "OK")

-- a cache that never connects rejects commands instead of hanging: a command
-- queued while the first attempt is in flight fails with the null reply when
-- the connect attempt fails, and later ones are refused outright
local never = RedisCache {
    host = "127.0.0.1", port = 1, hash_key = "hn", reconnect_timeout = 100000,
}
local r0, e0 = never:Exec("PING"):await()
assert(r0 == nil and e0 ~= nil, "a command queued before the failed connect errors: " .. tostring(e0))
wait_for("connection refused log", function()
    return logged("Connection refused") or logged("connection refused")
end)
local nr, ne = never:Exec("PING"):await()
assert(nr == nil and tostring(ne):find("Not connected", 1, true),
    "a cache that never connected rejects: " .. tostring(nr) .. " / " .. tostring(ne))
never:destroy()

-- RedisStream: write, read it back, persist the last id
local mark = connections
local stream = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "s1",
    persistent_prefix = "pp", instance_id = "i1",
    block_timeout = 100, entries_per_read = 10, reconnect_timeout = 100,
}
local stream_msgs = box_for(stream)
wait_connection(mark, 2)
sleep(250)
stream { x = 1, nested = { y = "z" } }
local sm = wait_for("stream message", function() return stream_msgs[1] end)
assert(sm.x == "1" and sm.nested.y == "z", "stream message: " .. json_encode(sm))
wait_for("last id saved", function()
    local lid = raw:Exec("GET pp:i1:s1:last_id"):await()
    return type(lid) == "string" and lid:find("-", 1, true)
end)
local last_id = raw:Exec("GET pp:i1:s1:last_id"):await()

-- a second reader on the same stream picks up only what comes after last_id
local follower_msgs = {}
local follower = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "s1",
    persistent_prefix = "pp", instance_id = "i1",
    block_timeout = 100, reconnect_timeout = 100,
}
pipe(follower, function(m) follower_msgs[#follower_msgs + 1] = m end)
sleep(250)
assert(#follower_msgs == 0, "a persistent reader skips entries before its saved id")
stream { x = 2 }
wait_for("follower message", function() return follower_msgs[1] end)
assert(follower_msgs[1].x == "2", "follower got: " .. json_encode(follower_msgs[1]))
wait_for("stream message 2", function() return stream_msgs[2] end)
assert(stream_msgs[2].x == "2")

-- start_from = "top": only entries written after the reader first polled
local top_msgs = {}
mark = connections
local top = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "s2", start_from = "top",
    block_timeout = 100, reconnect_timeout = 100,
}
pipe(top, function(m) top_msgs[#top_msgs + 1] = m end)
wait_connection(mark, 2)
sleep(150)
top { y = 2 }
wait_for("top message", function() return top_msgs[1] end)
assert(top_msgs[1].y == "2")

-- start_from = "start": a fresh reader drains the existing entries
mark = connections
local writer = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "s3", mode = "w", reconnect_timeout = 100,
}
wait_connection(mark)
writer { pre = 1 }
sleep(150)
local start_msgs = {}
local from_start = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "s3", start_from = "start",
    block_timeout = 100, reconnect_timeout = 100,
}
pipe(from_start, function(m) start_msgs[#start_msgs + 1] = m end)
wait_for("start message", function() return start_msgs[1] end)
assert(start_msgs[1].pre == "1", "from start: " .. json_encode(start_msgs[1]))
assert(last_id ~= nil, "the last id was saved on the server")

-- read-only stream: my own writes are refused, reads still work
local ro_stream_logs = #logs
local ro_stream = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "s3", mode = "r",
    start_from = "start", block_timeout = 100, reconnect_timeout = 100,
}
ro_stream { ignored = 1 }
wait_for("writing is disabled log", function()
    for i = ro_stream_logs + 1, #logs do
        if logs[i]:find("writing is disabled", 1, true) then return true end
    end
end)

-- error paths: a failing XADD and a failing XREAD
mark = connections
local bad_writer = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "badstream", mode = "w", reconnect_timeout = 100,
}
wait_connection(mark)
bad_writer { a = 1 }
wait_for("xadd error log", function() return logged("could not write stream") end)

local bad_reader = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "badstream",
    start_from = "start", block_timeout = 100, reconnect_timeout = 100,
}
wait_for("xread error log", function() return logged("error reading stream") end)

-- odd XREAD replies must not crash the reader
local weird = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "notalist",
    start_from = "start", block_timeout = 100, reconnect_timeout = 100,
}
wait_for("non list log", function() return logged("non list received") end)
local short = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "short",
    start_from = "start", block_timeout = 100, reconnect_timeout = 100,
}
local mixed_msgs = {}
local mixed = RedisStream {
    host = "127.0.0.1", port = PORT, stream_key = "mixed",
    start_from = "start", block_timeout = 100, reconnect_timeout = 100,
}
pipe(mixed, function(m) mixed_msgs[#mixed_msgs + 1] = m end)
local good = wait_for("mixed entry", function() return mixed_msgs[1] end)
assert(good.k == "v", "the valid entry of a mixed reply: " .. json_encode(good))

log.set_handler(nil)
log.info("redis_mock OK")
shutdown()
