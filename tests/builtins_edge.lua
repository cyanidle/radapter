-- Edge cases of the Lua builtins: bytes() conversions, fmt() argument kinds,
-- get()/set() paths and separators, json_encode options and timer validation.

after(10000, function()
    log.error("builtins_edge test timed out")
    os.exit(1)
end)

local function expect_error(fn, what)
    local ok, err = pcall(fn)
    assert(not ok, "'" .. what .. "' must raise")
    assert(tostring(err):find(what, 1, true), "unexpected error: " .. tostring(err))
end

-- bytes() accepts nil, strings, byte tables and bytes values
assert(bytes(nil):size() == 0)
assert(bytes("hi") == bytes { 104, 105 })
assert(bytes(bytes("hi")) == bytes("hi"))
assert(bytes { 1, nil, 3 }:size() == 1, "the table form stops at the first nil")
expect_error(function() return bytes(12) end, "bytes(): cannot convert a number")
expect_error(function() return bytes(true) end, "bytes(): cannot convert a boolean")
expect_error(function() return bytes(function() end) end, "bytes(): cannot convert a function")
expect_error(function() return bytes { 256 } end, "not a byte")
expect_error(function() return bytes { -1 } end, "not a byte")
expect_error(function() return bytes { 1.5 } end, "not a byte")
expect_error(function() return bytes { "x" } end, "not a byte")

-- fmt() renders every Lua value kind
assert(fmt("{}", true) == "true")
assert(fmt("{}", function() end) == "<func>")
assert(fmt("{}", coroutine.create(function() end)) == "<thread>")
assert(fmt("{}", { a = 1 }) == '{"a":1}')
assert(fmt("{}", nil) == "<nil>")
assert(fmt("{}", bytes("a")) == "bytes[1]: 61")
assert(fmt("plain") == "plain")
expect_error(function() return fmt("{:.3f}", true) end, "invalid format specifier")

-- get()/set() paths, missing keys and separators
do
    local t = { a = { b = { c = 1 } }, list = { 10, 20 } }
    assert(get(t, "") == t, "an empty path returns the table")
    assert(get(t, ":") == t, "a bare separator returns the table")
    assert(get(t, "a:b:c") == 1)
    assert(get(t, "a:b:nope") == nil, "a missing key is nil")
    assert(get(t, "a:nope:c") == nil, "a missing intermediate is nil")
    assert(get(t, "list:[2]") == 20, "a bracketed index selects a list item")
    assert(get({ a = 1 }, "a:b") == nil, "a path through a non-table is nil")
    assert(get({ x = { y = 3 } }, "x.y", ".") == 3, "a custom separator")
    assert(get(t, "a:b:c", nil) == 1, "a nil separator defaults to ':'")
    expect_error(function() return get(t, "a", "") end,
        "empty 'sep' parameter #3 passed to get()")
    expect_error(function() return set(t, "a", 1, "") end,
        "empty 'sep' parameter #4 passed to set()")
    expect_error(function() return get(t, "a", 5) end, "string expected")

    local out = {}
    assert(set(out, "x:y:z", 5) == out, "set returns its table argument")
    assert(out.x.y.z == 5)
    assert(set(out, "p.q", 7, ".") == out)
    assert(out.p.q == 7)
    local replaced = { a = 1 }
    set(replaced, "a:b", 2)
    assert(type(replaced.a) == "table" and replaced.a.b == 2,
        "a non-table intermediate is replaced by a table")
    assert(set(out, "", 1) == out, "an empty path is a no-op")
end

-- json_encode options
do
    assert(json_encode { a = 1 } == '{"a":1}')
    local pretty = json_encode({ a = 1 }, { pretty = true })
    assert(pretty:find("\n", 1, true), "pretty json spans lines: " .. pretty)
    assert(json_encode({ a = 1 }, {}) == json_encode { a = 1 })
    expect_error(function() return json_encode({}, 1) end, "opts (arg #2) must be a table")
    expect_error(function() return json_encode({}, "x") end, "opts (arg #2) must be a table")
end

-- timers validate their period and stop cleanly
expect_error(function() each(-1, function() end) end, "Negative period passed")
expect_error(function() after(-5, function() end) end, "Negative period passed")

local ticks = 0
local repeat_timer = each(20, function() ticks = ticks + 1 end)

local logged = {}
log.set_handler(function(m)
    logged[#logged + 1] = tostring(m.msg)
end)
after(10, function() error("timer boom") end)

after(100, function()
    repeat_timer:Stop()
    repeat_timer:Stop()
    local stopped_at = ticks
    assert(stopped_at >= 2, "the repeating timer must have fired: " .. stopped_at)
    after(60, function()
        assert(ticks == stopped_at, "a stopped timer must not fire again")
        log.set_handler(nil)
        local saw_error = false
        for _, m in ipairs(logged) do
            if m:find("timer boom", 1, true) then saw_error = true end
        end
        assert(saw_error, "an error in a timer callback must be logged")
        log.info("builtins_edge OK")
        shutdown()
    end)
end)
