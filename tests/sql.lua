-- Self-checking test for the Sql worker's SQLite backend (in-memory, no files).
-- Run with: radapter tests/sql.lua

local checks = {
    create = true, insert = true, typed = true, nulls = true, blob0 = true,
    update = true, empty_result = true, many = true, cb_params = true,
    err = true, await_err = true, param_mismatch = true, empty_stmt = true,
    lower_type = true, concurrent = true, bad_type = true,
}
local function pass(name)
    if not checks[name] then return end
    checks[name] = nil
    log.info("PASS: {}", name)
    if next(checks) == nil then
        log.info("sql test OK")
        shutdown()
    end
end

after(5000, function()
    local missing = {}
    for k in pairs(checks) do missing[#missing + 1] = k end
    log.error("FAIL, missing: {}", table.concat(missing, ", "))
    os.exit(1)
end)

local db = Sql { type = "QSQLITE", db = ":memory:" }

local rows, err = db:Exec("CREATE TABLE t (i integer, r real, s text, b blob, n)"):await()
assert(err == nil, tostring(err))
pass("create")

rows, err = db:Exec("INSERT INTO t VALUES (?, ?, ?, ?, ?)", {
    9007199254740993, 12.5, "hello", bytes("abc"), 7
}):await()
assert(err == nil, tostring(err))
pass("insert")

rows, err = db:Exec("SELECT i, r, s, b, n FROM t"):await()
assert(err == nil, tostring(err))
assert(rows[1][1] == 9007199254740993, "big int exact: " .. tostring(rows[1][1]))
assert(rows[1][2] == 12.5, "real: " .. tostring(rows[1][2]))
assert(rows[1][3] == "hello", "text: " .. tostring(rows[1][3]))
assert(rows[1][4]:str() == "abc", "blob: " .. tostring(rows[1][4]))
assert(rows[1][5] == 7, "int col: " .. tostring(rows[1][5]))
pass("typed")

rows, err = db:Exec("SELECT NULL, 1, NULL"):await()
assert(err == nil, tostring(err))
assert(rows[1][1] == nil and rows[1][2] == 1 and rows[1][3] == nil, "null row: " .. json_encode(rows))
pass("nulls")

-- blob with an embedded NUL survives the roundtrip
db:Exec("INSERT INTO t (b) VALUES (?)", { bytes("a\0b") }):await()
rows, err = db:Exec("SELECT b FROM t WHERE i IS NULL"):await()
assert(err == nil and rows[1][1]:str() == "a\0b", "blob with nul: " .. tostring(rows[1][1]))
pass("blob0")

db:Exec("UPDATE t SET s = ? WHERE i = ?", { "world", 9007199254740993 }):await()
rows = db:Exec("SELECT s FROM t WHERE i = ?", { 9007199254740993 }):await()
assert(rows[1][1] == "world", "update: " .. tostring(rows[1][1]))
pass("update")

rows, err = db:Exec("SELECT * FROM t WHERE i = -1"):await()
assert(err == nil and #rows == 0, "empty result")
pass("empty_result")

db:Exec("DELETE FROM t"):await()
db:Exec("BEGIN"):await()
local n = 50
for i = 1, n do
    db:Exec("INSERT INTO t (i, s) VALUES (?, ?)", { i, "row" .. i })
end
db:Exec("COMMIT"):await()
rows, err = db:Exec("SELECT count(*) FROM t"):await()
assert(err == nil and rows[1][1] == n, "count: " .. json_encode(rows))
pass("many")

db:Exec("SELECT s FROM t WHERE i = ?", { 1 }, function(res, e)
    assert(e == nil, tostring(e))
    assert(res[1][1] == "row1", "cb params: " .. json_encode(res))
    pass("cb_params")
end)

db:Exec("SLECT * FROM t", function(res, e)
    assert(res == nil, "res should be nil")
    assert(type(e) == "string" and e ~= "", "err string expected, got " .. tostring(e))
    pass("err")
end)

local r2, e2 = db:Exec("SELECT * FROM missing_table"):await()
assert(r2 == nil and type(e2) == "string", "await err: " .. tostring(r2) .. " " .. tostring(e2))
pass("await_err")

local r3, e3 = db:Exec("SELECT ?", { 1, 2 }):await()
assert(r3 == nil and type(e3) == "string", "param mismatch: " .. tostring(e3))
pass("param_mismatch")

local r4, e4 = db:Exec("   -- nothing here"):await()
assert(r4 == nil and type(e4) == "string", "empty statement: " .. tostring(e4))
pass("empty_stmt")

local db2 = Sql { type = "sqlite", db = ":memory:" }
local r5, e5 = db2:Exec("SELECT 1 + 1"):await()
assert(e5 == nil and r5[1][1] == 2, "sqlite alias: " .. tostring(e5))
pass("lower_type")

local pending = {}
for i = 1, 10 do
    pending[i] = db:Exec("SELECT ? + 1", { i })
end
local results = gather(pending):await()
for i = 1, 10 do
    assert(results[i][1][1] == i + 1, "concurrent " .. i .. ": " .. json_encode(results[i]))
end
pass("concurrent")

local ok, berr = pcall(function() return Sql { type = "QMYSQL", db = "x" } end)
assert(not ok and tostring(berr):find("unsupported database type"), "bad type: " .. tostring(berr))
pass("bad_type")
