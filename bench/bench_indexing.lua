-- Path indexing cost in Lua, and the engine's message notification path:
--   * direct table indexing vs get()/filter()/wrap() path helpers, by depth
--   * real worker notifications: reading, iterating, serializing and forwarding
--     the message table
--
-- Timed bodies rotate over a small pool of inputs and write BENCH_SINK so the
-- LuaJIT build cannot hoist or eliminate the measured work.

local B = require "bench_lib"

local POOL = 8

local function pool(make)
    local t = {}
    for i = 1, POOL do
        t[i] = make()
    end
    return t
end

local function pick(t, i)
    return t[(i % POOL) + 1]
end

local function read_leaf(msg, depth)
    local node = msg
    for _ = 1, depth do
        node = node.a
    end
    return node[1]
end

local function read_msg(node, depth)
    for _ = 1, depth do
        node = node.a
    end
    return node[1]
end

return function(env)
    print("\n[indexing: Lua path access]")
    local section = "indexing (Lua)"

    for _, depth in ipairs {1, 2, 4, 8} do
        local msgs = pool(function()
            return B.tree(depth, 1)
        end)
        local path = B.tree_path(depth)
        B.bench(section, string.format("direct index depth=%d", depth),
            function(i)
                BENCH_SINK = read_leaf(pick(msgs, i), depth)
            end, {meta = {depth = depth}})

        B.bench(section, string.format("get() path depth=%d", depth),
            function(i)
                BENCH_SINK = get(pick(msgs, i), path)
            end, {meta = {depth = depth}})

        local f = filter(string.rep("a:", depth - 1) .. "a")
        B.bench(section, string.format("filter() path depth=%d", depth),
            function(i)
                BENCH_SINK = f(pick(msgs, i))
            end, {meta = {depth = depth}})
    end

    local depth = 4
    local inner = B.tree(depth, 1)
    local bare = pool(function()
        return inner
    end)
    local wrapped = pool(function()
        return {payload = inner}
    end)
    B.bench(section, "wrap('payload') depth=4",
        function(i)
            BENCH_SINK = wrap("payload")(pick(bare, i))
        end, {meta = {depth = depth}})
    B.bench(section, "unwrap('payload') depth=4",
        function(i)
            BENCH_SINK = unwrap("payload")(pick(wrapped, i))
        end, {meta = {depth = depth}})

    local bench = env.bench
    if not bench then
        print("\n[message notify]  skipped: radapter_bench_plugin not loaded")
        return
    end

    print("\n[message notify: engine notifications]")
    local notify_section = "message notify"
    local sink = Bench {name = "bench_index_sink"}
    local cases = {
        {depth = 1, width = 1},
        {depth = 2, width = 1},
        {depth = 3, width = 1},
        {depth = 4, width = 1},
        {depth = 6, width = 1},
        {depth = 1, width = 8},
        {depth = 2, width = 8},
        {depth = 1, width = 64},
        {depth = 2, width = 32},
        {depth = 3, width = 16},
    }

    for _, case in ipairs(cases) do
        local d, width = case.depth, case.width
        local nodes = B.tree_nodes(d, width)
        local label = string.format("depth=%d width=%d nodes=%d", d, width, nodes)
        bench:Prepare(d, width)
        local fresh = bench:DeepCached()

        local captured
        local cancel_capture = pipe(bench, function(m)
            captured = m
        end)
        bench:EchoCached()
        cancel_capture()

        B.bench(notify_section, "DeepCached, no read         " .. label,
            function()
                BENCH_SINK = bench:DeepCached()
            end, {meta = {nodes = nodes}})

        local cancel_none = pipe(bench, function()
        end)
        B.bench(notify_section, "notify, no read             " .. label,
            function()
                bench:EchoCached()
            end, {meta = {nodes = nodes}})
        cancel_none()

        local cancel_read = pipe(bench, function(m)
            BENCH_SINK = read_msg(m, d)
        end)
        B.bench(notify_section, "notify + read leaf          " .. label,
            function()
                bench:EchoCached()
            end, {meta = {nodes = nodes}})
        cancel_read()

        B.bench(notify_section, "DeepCached + read leaf      " .. label,
            function()
                BENCH_SINK = read_leaf(bench:DeepCached(), d)
            end, {meta = {nodes = nodes}})

        B.bench(notify_section, "read leaf (captured msg)    " .. label,
            function()
                BENCH_SINK = read_msg(captured, d)
            end, {meta = {nodes = nodes}})

        B.bench(notify_section, "tostring (msg)              " .. label,
            function()
                BENCH_SINK = tostring(captured)
            end, {meta = {nodes = nodes}})

        B.bench(notify_section, "pairs over root             " .. label,
            function()
                local n = 0
                for _, _ in pairs(captured) do
                    n = n + 1
                end
                BENCH_SINK = n
            end, {meta = {nodes = nodes}})

        B.bench(notify_section, "forward captured msg        " .. label,
            function()
                sink(captured)
            end, {meta = {nodes = nodes}})

        B.bench(notify_section, "forward fresh table         " .. label,
            function()
                sink(fresh)
            end, {meta = {nodes = nodes}})

    end
end
