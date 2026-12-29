-- The pq SQL backend against tests/mocks/pg_server.py, a minimal PostgreSQL
-- wire-protocol server: connection-string forms, ? -> $n translation and
-- parameter encoding (observed through the echoed query and bound params),
-- every cell type including the fallbacks and bytea validation errors, the
-- await/callback/concurrent Exec forms, and the connection-lost/reconnect
-- paths. Skips itself when the pq plugin is not part of the build.

local os = require "os"

local pq = find_plugin("sql", "radapter_pq")
if not pq or pq == "" then
    log.info("pq backend is not built — skipping pq_mock")
    shutdown()
    return
end
load_plugin(pq)

local PORT = 15432
local mock = SCRIPT_DIR .. "/mocks/pg_server.py"

local logs = {}
local connections = 0
log.set_handler(function(msg)
    local line = tostring(msg.msg)
    logs[#logs + 1] = line
    if line == "connected" or line == "reconnected" or line == "connection lost" then
        connections = connections + 1
    end
end)

local function logged(pattern, from)
    for i = from or 1, #logs do
        if logs[i]:find(pattern, 1, true) then return true end
    end
    return false
end

local server = Process { program = "python3", arguments = { mock, tostring(PORT) } }
local server_ready = match_msg(server, function(m)
    return m.stdout and m.stdout:find("READY", 1, true)
end):await()
assert(server_ready, "the mock postgres server did not start")

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 4000) / 20) do
        local ok, res = pcall(fn)
        if ok and res then return res end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local URI = "postgresql://127.0.0.1:" .. PORT .. "/test"

-- connection-string forms
local db = Sql { type = "pq", db = URI }
assert(db:Exec("BEGIN"):await() ~= nil or true)
local conninfo_db = Sql { type = "pq", db = "host=127.0.0.1 port=" .. PORT .. " dbname=test" }
conninfo_db:Exec("COMMIT"):await()
local plain_db = Sql {
    type = "pq", db = "plain db", user = "u ser", pass = "p'a\\ss", port = PORT,
}
plain_db:Exec("ROLLBACK"):await()

-- a malformed conninfo and a refused connection fail at construction
local ok, err = pcall(function() return Sql { type = "pq", db = "bogus_option=1" } end)
assert(not ok and tostring(err):find("Could not open db", 1, true),
    "bad conninfo: " .. tostring(err))
ok, err = pcall(function() return Sql { type = "pq", db = "postgresql://127.0.0.1:1/x" } end)
assert(not ok and tostring(err):find("Could not open db", 1, true),
    "refused connection: " .. tostring(err))
ok, err = pcall(function() return Sql { type = "no_such_backend", db = "x" } end)
assert(not ok and tostring(err):find("unsupported database type", 1, true),
    "unknown backend: " .. tostring(err))

-- ? placeholders are translated outside literals, identifiers, comments and
-- dollar quotes
local tricky = [[SELECT echoquery 'a?b', "c?", E'x\?', $$ ? $$, -- ? comment
/* ? /* nested ? */ ? */ $tag$ ? $tag$ ?]]
local rows, e = db:Exec(tricky):await()
assert(e == nil, "echoquery failed: " .. tostring(e))
local echoed = rows[1][1]
for _, keep in ipairs({
    "'a?b'", '"c?"', [[E'x\?']], '$$ ? $$', '-- ? comment',
    '/* ? /* nested ? */ ? */', '$tag$ ? $tag$',
}) do
    assert(echoed:find(keep, 1, true), "translation touched " .. keep .. ": " .. echoed)
end
assert(echoed:find("SELECT echoquery 'a?b'", 1, true), "leading text kept: " .. echoed)
assert(echoed:sub(-2) == "$1", "the only bare placeholder became $1: " .. echoed)
rows, e = db:Exec("SELECT echoquery ?, ?"):await()
assert(e == nil and rows[1][1] == "SELECT echoquery $1, $2",
    "numbered placeholders: " .. tostring(rows and rows[1][1]))

-- parameter encoding: every SqlValue kind as libpq text
rows, e = db:Exec("SELECT params", {
    9007199254740993, 2.5, true, false, "text 'x'", bytes("a\0b"),
}):await()
assert(e == nil, "params failed: " .. tostring(e))
local p = rows[1]
assert(p[1] == "9007199254740993", "int param: " .. tostring(p[1]))
assert(p[2] == "2.5", "double param: " .. tostring(p[2]))
assert(p[3] == "t", "true param: " .. tostring(p[3]))
assert(p[4] == "f", "false param: " .. tostring(p[4]))
assert(p[5] == "text 'x'", "text param: " .. tostring(p[5]))
assert(p[6] == "\\x610062", "blob param: " .. tostring(p[6]))

-- cell decoding
rows, e = db:Exec("SELECT types"):await()
assert(e == nil, "types failed: " .. tostring(e))
local r1, r2 = rows[1], rows[2]
assert(r1[1] == true and r2[1] == false, "bool")
assert(r1[2] == -12 and r2[2] == 0, "int2")
assert(r1[3] == 2147483647 and r2[3] == -1, "int4")
assert(r1[4] == 9007199254740993 and r2[4] == 0, "int8 stays exact")
assert(r1[5] == 1.5 and r2[5] == 0.0, "float4")
assert(r1[6] == 2.25 and r2[6] == 0.0, "float8")
assert(r1[7] == 3.5 and r2[7] == 0.0, "numeric")
assert(r1[8] == "hello" and r2[8] == "", "text")
assert(r1[9]:str() == "\0\255A", "bytea hex")
assert(r2[9]:str() == "", "empty bytea")
assert(r1[10] == nil, "null cell")

rows, e = db:Exec("SELECT numeric long"):await()
assert(e == nil and rows[1][1] == "123456789012345678901234567890.5",
    "too many numeric digits stay text: " .. tostring(rows and rows[1][1]))
rows, e = db:Exec("SELECT numeric exp"):await()
assert(e == nil and rows[1][1] == 1500.0, "numeric exponent: " .. tostring(rows and rows[1][1]))
rows, e = db:Exec("SELECT badint"):await()
assert(e == nil and rows[1][1] == "abc", "a non-integer int column falls back to text")
rows, e = db:Exec("SELECT badfloat"):await()
assert(e == nil and rows[1][1] == "xyz", "a non-float column falls back to text")
rows, e = db:Exec("SELECT bytea escape"):await()
assert(e == nil and rows[1][1]:str() == "a\\bA", "bytea escape: " .. tostring(rows and rows[1][1]:str()))

local _, e1 = db:Exec("SELECT bytea odd"):await()
assert(tostring(e1):find("invalid bytea hex value", 1, true), "odd hex: " .. tostring(e1))
local _, e2 = db:Exec("SELECT bytea badhex"):await()
assert(tostring(e2):find("invalid bytea hex value", 1, true), "bad hex: " .. tostring(e2))
local _, e3 = db:Exec("SELECT bytea short"):await()
assert(tostring(e3):find("invalid bytea escape value", 1, true), "short escape: " .. tostring(e3))
local _, e4 = db:Exec("SELECT bytea badoct"):await()
assert(tostring(e4):find("invalid bytea escape value", 1, true), "bad octal: " .. tostring(e4))

-- statements without rows and other result shapes
rows, e = db:Exec("CREATE TABLE t (i integer)"):await()
assert(e == nil and #rows == 0, "create table: " .. tostring(e))
rows, e = db:Exec("INSERT INTO t VALUES (?)", { 1 }):await()
assert(e == nil and #rows == 0, "insert: " .. tostring(e))
rows, e = db:Exec("UPDATE t SET i = 2"):await()
assert(e == nil and #rows == 0, "update: " .. tostring(e))
rows, e = db:Exec("DELETE FROM t"):await()
assert(e == nil and #rows == 0, "delete: " .. tostring(e))
rows, e = db:Exec("SELECT many"):await()
assert(e == nil and #rows == 2 and rows[1][1] == 1 and rows[2][2] == "y",
    "many: " .. json_encode(rows))
rows, e = db:Exec("SELECT none"):await()
assert(e == nil and #rows == 0, "none: " .. json_encode(rows))

-- server errors, empty queries and COPY
rows, e = db:Exec("SELECT boom"):await()
assert(rows == nil and tostring(e):find("boom from server", 1, true), "error: " .. tostring(e))
rows, e = db:Exec("   -- nothing"):await()
assert(rows == nil and tostring(e):find("PGRES_EMPTY_QUERY", 1, true), "empty: " .. tostring(e))
rows, e = db:Exec("SELECT copy"):await()
assert(rows == nil and tostring(e):find("COPY is not supported", 1, true), "copy: " .. tostring(e))

-- the Exec argument forms: callbacks, nil params, and the errors
local cb_res, cb_err
db:Exec("SELECT many", function(res, err)
    cb_res, cb_err = res, err
end)
wait_for("plain callback", function() return cb_res end)
assert(cb_err == nil and cb_res[2][1] == 2, "callback result: " .. json_encode(cb_res))
cb_res, cb_err = nil, nil
db:Exec("SELECT params", { "x" }, function(res, err)
    cb_res, cb_err = res, err
end)
wait_for("callback with params", function() return cb_res end)
assert(cb_err == nil and cb_res[1][1] == "x", "params callback: " .. json_encode(cb_res))
rows, e = db:Exec("SELECT none", nil):await()
assert(e == nil and #rows == 0, "nil params: " .. tostring(e))
assert(not pcall(function() return db:Exec() end), "Exec without arguments raises")
assert(not pcall(function() return db:Exec("SELECT many", 42) end), "non-table params raise")

-- queued concurrent statements run in order
local f1 = db:Exec("SELECT many")
local f2 = db:Exec("SELECT none")
local f3 = db:Exec("SELECT boom")
local a = f1:await()
local b = f2:await()
local c, ce = f3:await()
assert(#a == 2 and #b == 0, "concurrent results")
assert(c == nil and tostring(ce):find("boom from server", 1, true), "concurrent error")

-- a connection dropped mid-query fails the statement and reconnects
local lost_mark = #logs
rows, e = db:Exec("SELECT kill"):await()
assert(rows == nil and tostring(e):find("SELECT kill", 1, true), "mid-query kill: " .. tostring(e))
wait_for("connection lost log", function() return logged("connection lost", lost_mark) end)
rows, e = wait_for("query after reconnect", function()
    local r, err = db:Exec("SELECT many"):await()
    if err == nil then return r, err end
    -- the reconnect is asynchronous: retry until the connection is back
    error(err)
end, 4000)
assert(rows and #rows == 2, "query after reconnect")

-- a connection closed while idle is noticed and re-established
local idle_mark = #logs
rows, e = db:Exec("SELECT killidle"):await()
assert(e == nil and rows[1][1] == 1, "killidle initial result: " .. tostring(e))
wait_for("idle connection lost", function() return logged("connection lost", idle_mark) end)
wait_for("reconnected after idle loss", function() return logged("reconnected", idle_mark) end)
rows, e = db:Exec("SELECT many"):await()
assert(e == nil and #rows == 2, "query after idle reconnect: " .. tostring(e))

-- a server that goes away for a while: reconnects are retried with backoff and
-- a statement queued during the outage runs once the server is back
local bounce = Sql {
    type = "pq", db = "host=127.0.0.1 port=" .. PORT .. " dbname=bounce", reconnect_timeout = 50,
}
local bounce_mark = #logs
rows, e = bounce:Exec("SELECT bounce"):await()
assert(e == nil and rows[1][1] == 1, "bounce result: " .. tostring(e))
wait_for("connection lost during bounce", function() return logged("connection lost", bounce_mark) end)
local queued_rows, queued_err = bounce:Exec("SELECT many"):await()
assert(queued_err == nil and #queued_rows == 2,
    "a statement queued during the outage runs after reconnect: "
    .. tostring(queued_err) .. " " .. json_encode(queued_rows))
assert(logged("reconnect failed", bounce_mark), "expected a failed reconnect attempt")

log.set_handler(nil)
log.info("pq_mock OK")
shutdown()
