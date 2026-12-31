-- Demo of the promise/fiber API: any function may await directly; spawn()
-- detaches a task onto its own fiber so it runs concurrently with the caller.

local echo_in = promisify(function (time, arg, callback)
    after(time, function ()
        log ("Timer callback with: {}", arg)
        callback(arg)
    end)
end)

-- A plain function: awaits suspend it (and its caller) until settled
local function async_simple (arg1, arg2)
    log "Test Start!"

    log("ARGS: {}", {arg1, arg2})

    local A = echo_in(1000, 123):await()
    log "A calculated!"

    local B = echo_in(3000, 321):await()
    log "B calculated!"

    log("a: {}, b: {}", A, B)

    sleep(1000)

    return A + B
end

-- spawn accepts any callable, like promise() does
local callable = setmetatable({}, { __call = function (_, a) return a * 2 end })
local doubled = spawn(callable, 21):await()
if doubled ~= 42 then
    log.error("spawn: callable target expected 42, got {}", tostring(doubled))
    os.exit(1)
end

-- sleep() validates its argument
do
    local ok, err = pcall(sleep, "100")
    assert(not ok and tostring(err):find("number expected"), "sleep('100') must raise: " .. tostring(err))
    ok, err = pcall(sleep, -1)
    assert(not ok and tostring(err):find("negative"), "sleep(-1) must raise: " .. tostring(err))
end

-- with_timeout: an awaitable bounded by a deadline
do
    local function delayed(ms, value)
        return promise(function (done) after(ms, function () done(value) end) end)
    end

    local res, err = with_timeout(delayed(20, "done"), 500):await()
    assert(res == "done" and err == nil,
        "with_timeout passes the result: " .. tostring(res) .. ", " .. tostring(err))

    res, err = with_timeout(delayed(500, "late"), 30):await()
    assert(res == nil and err == "timeout of 30",
        "with_timeout rejects on timeout: " .. tostring(res) .. ", " .. tostring(err))

    local failed = promise(function (done) done(nil, "original") end)
    res, err = with_timeout(failed, 500):await()
    assert(res == nil and err == "original",
        "with_timeout passes the awaitable error: " .. tostring(err))

    res, err = with_timeout(promise(function (done) done(7) end), 500):await()
    assert(res == 7 and err == nil, "with_timeout handles a synchronous result: " .. tostring(res))

    local sub_res, sub_err
    with_timeout(delayed(400, "late"), 30)(function (r, e) sub_res, sub_err = r, e end)
    sleep(100)
    assert(sub_res == nil and sub_err == "timeout of 30",
        "with_timeout callback form: " .. tostring(sub_err))

    -- a native (worker) promise: the connection to :1 is refused at once
    local http = Http { base_url = "http://127.0.0.1:1" }
    res, err = with_timeout(http:Get("/x"), 2000):await()
    assert(res == nil and tostring(err):find("connect", 1, true),
        "with_timeout on a native promise: " .. tostring(err))

    local ok, e = pcall(with_timeout, failed, "100")
    assert(not ok and tostring(e):find("number expected", 1, true),
        "with_timeout: a non-number timeout must raise: " .. tostring(e))
    ok, e = pcall(with_timeout, failed, -1)
    assert(not ok and tostring(e):find("negative", 1, true),
        "with_timeout: a negative timeout must raise: " .. tostring(e))
    ok, e = pcall(with_timeout, "not a promise", 100)
    assert(not ok and tostring(e):find("promise expected", 1, true),
        "with_timeout: a non-promise awaitable must raise: " .. tostring(e))
end

-- spawn: the promise settles with the result of the call (nil, err) on error
local entry = spawn(async_simple, 23, 25)

-- Subscription form instead of :await()
entry(function (res, err)
    log("RES: {} ERR: {}", res, err)
    if err ~= nil or res ~= 444 then
        log.error("spawn: expected the call result 444, got {}", tostring(res))
        os.exit(1)
    end
    log "Entry done!"
    shutdown()
end)
