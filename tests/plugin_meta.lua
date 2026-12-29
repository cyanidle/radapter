-- Plugin metadata: reading the embedded metadata blob from a file (plugin_meta)
-- validates every field and reports the reason, and find_plugin/load_plugin
-- filter and reject files by category, name, architecture and ABI minor.

local os = require "os"
local lfs = require "lfs"

after(20000, function()
    log.error("plugin_meta test timed out")
    os.exit(1)
end)

local EXE = app_info().executable
local MARK = "RADAPTER_PLUGIN_META:"

local root = os.tmpname()
os.remove(root)
assert(lfs.mkdir(root), "cannot mkdir " .. root)

local function write(path, content)
    local f = assert(io.open(path, "wb"))
    f:write(content)
    f:close()
end

local function blob(json)
    return MARK .. json .. "\0"
end

local function expect_meta_error(path, expected)
    local ok, err = pcall(plugin_meta, path)
    assert(not ok, "plugin_meta(" .. path .. ") must fail")
    assert(tostring(err):find(expected, 1, true),
        "expected '" .. expected .. "', got: " .. tostring(err))
end

local n = 0
local function meta_file(content)
    n = n + 1
    local path = string.format("%s/meta_%d.bin", root, n)
    write(path, content)
    return path
end

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

-- probe whether this build reads plugin files from Lua at all (a static
-- non-musl build only knows its linked-in plugins)
local static_only = false
do
    local ok, err = pcall(plugin_meta, root .. "/does-not-exist.bin")
    if not ok and tostring(err):find("linked into this executable", 1, true) then
        static_only = true
    end
end

if static_only then
    log.info("plugin_meta file checks skipped (static build)")
else
    expect_meta_error(root .. "/no-such-file.bin", "cannot open")

    expect_meta_error(meta_file("plain text, no marker\n"), "no radapter plugin metadata")

    local valid = '{"format":1,"name":"probe","category":"radapter","arch":"x86_64","minor_version":7}'
    local m = plugin_meta(meta_file(blob(valid)))
    assert(m.name == "probe" and m.category == "radapter" and m.arch == "x86_64"
        and m.minor_version == 7, "valid metadata must round-trip")

    -- bad JSON, non-object, bad or missing format
    expect_meta_error(meta_file(blob("{broken")), "invalid plugin metadata JSON")
    expect_meta_error(meta_file(blob("{}")), "unsupported plugin metadata format")
    expect_meta_error(meta_file(blob('{"format":2}')), "unsupported plugin metadata format")
    expect_meta_error(meta_file(blob('{"format":"1"}')), "unsupported plugin metadata format")
    expect_meta_error(meta_file(blob('{"format":99999999999}')),
        "unsupported plugin metadata format")

    -- required fields, one missing at a time
    expect_meta_error(meta_file(blob('{"format":1}')), "no name")
    expect_meta_error(meta_file(blob('{"format":1,"name":""}')), "no name")
    expect_meta_error(meta_file(blob('{"format":1,"name":"x"}')), "no category")
    expect_meta_error(meta_file(blob('{"format":1,"name":"x","category":""}')), "no category")
    expect_meta_error(meta_file(blob('{"format":1,"name":"x","category":"c"}')), "no arch")
    expect_meta_error(meta_file(blob('{"format":1,"name":"x","category":"c","arch":""}')),
        "no arch")
    expect_meta_error(
        meta_file(blob('{"format":1,"name":"x","category":"c","arch":"a"}')), "no minor_version")
    expect_meta_error(
        meta_file(blob('{"format":1,"name":"x","category":"c","arch":"a","minor_version":"1"}')),
        "no minor_version")
    expect_meta_error(
        meta_file(blob('{"format":1,"name":"x","category":"c","arch":"a","minor_version":1.5}')),
        "no minor_version")

    -- marker text without a JSON object after it is skipped; the next real
    -- metadata block in the same file still counts
    local mixed = MARK .. "junk" .. "\0" .. blob(valid)
    local mm = plugin_meta(meta_file(mixed))
    assert(mm.name == "probe", "the second marker block must be found")

    -- an over-long JSON candidate without a terminator is not metadata
    expect_meta_error(meta_file(MARK .. "{" .. string.rep("x", 5000)),
        "no radapter plugin metadata")

    -- metadata across the 64 KiB read boundary (marker at 65515: the JSON starts
    -- exactly at the end of the first chunk; and at 65530: the marker itself is cut)
    local pad1 = string.rep("A", 65536 - #MARK)
    local m1 = plugin_meta(meta_file(pad1 .. blob(valid)))
    assert(m1.name == "probe", "metadata starting at the chunk boundary must be found")
    local pad2 = string.rep("A", 65536 - #MARK + 15)
    local m2 = plugin_meta(meta_file(pad2 .. blob(valid)))
    assert(m2.name == "probe", "metadata spanning the chunk boundary must be found")

    -- find_plugin / load_plugin against a directory of hand-made plugin files
    local real
    local probe = find_plugin("radapter", "radapter_test_plugin")
    if probe then
        local ok, m0 = pcall(plugin_meta, probe)
        if ok then real = m0 end
    end
    if not real then
        log.info("plugin_meta directory checks skipped (no test plugin metadata)")
    else
        local ext = package.config:sub(1, 1) == "\\" and ".dll" or ".so"
        local prefix = package.config:sub(1, 1) == "\\" and "" or "lib"
        local dir = root .. "/plugdir"
        assert(lfs.mkdir(dir), "cannot mkdir " .. dir)
        local function pfile(name, json)
            write(dir .. "/" .. prefix .. name .. ext, MARK .. json .. "\0")
            return dir .. "/" .. prefix .. name .. ext
        end
        local function meta_json(name, category, arch, minor)
            return string.format(
                '{"format":1,"name":"%s","category":"%s","arch":"%s","minor_version":%d}',
                name, category, arch, minor)
        end
        pfile("fake_good", meta_json("fake_good", "radapter", real.arch, real.minor_version))
        pfile("fake_othercat", meta_json("fake_othercat", "sql", real.arch, real.minor_version))
        pfile("fake_wrongarch", meta_json("fake_wrongarch", "radapter", "mips",
            real.minor_version))
        pfile("fake_wrongminor", meta_json("fake_wrongminor", "radapter", real.arch,
            real.minor_version + 1))
        write(dir .. "/" .. prefix .. "plain" .. ext, "not a plugin")

        local child = root .. "/child.lua"
        write(child, [[
local arch, minor, dir = args[1], tonumber(args[2]), args[3]
log.set_level("D")
local ext = package.config:sub(1, 1) == "\\" and ".dll" or ".so"
local prefix = package.config:sub(1, 1) == "\\" and "" or "lib"
local function file(name) return dir .. "/" .. prefix .. name .. ext end
local function expect_error(fn, expected)
    local ok, err = pcall(fn)
    assert(not ok, "must raise: " .. expected)
    assert(tostring(err):find(expected, 1, true), "expected '" .. expected .. "', got: " .. tostring(err))
end
assert(find_plugin("radapter", "fake_good") == file("fake_good"), "find by category and name")
assert(find_plugin("sql", "fake_othercat") == file("fake_othercat"), "find by category only")
assert(find_plugin("radapter", "fake_wrongarch") == nil, "wrong arch is skipped")
assert(find_plugin("radapter", "fake_wrongminor") == nil, "wrong ABI minor is skipped")
assert(find_plugin("no-such-category", "fake_good") == nil, "unknown category")
expect_error(function() load_plugin(file("fake_wrongarch")) end, "built for mips")
expect_error(function() load_plugin(file("fake_wrongminor")) end, "ABI minor")
expect_error(function() load_plugin(file("plain")) end, "no radapter plugin metadata")
expect_error(function() load_plugin(file("fake_good")) end, "Could not load")
expect_error(function() load_plugin("fake_good") end, "Could not load fake_good")
print("PLUGIN_META_CHILD_OK")
shutdown()
]])

        local cmd = string.format("RADAPTER_PLUGIN_DIRS=%q %q %q %q %d %q",
            dir, EXE, child, real.arch, real.minor_version, dir)
        local proc = Process { program = "/bin/sh", arguments = { "-c", cmd },
            merge_stderr = true }
        local out, code = "", nil
        pipe(proc, function(m)
            if m.stdout then out = out .. m.stdout end
        end)
        pipe(proc.events, function(ev)
            if ev.finished then code = ev.exit_code end
        end)
        wait_for("plugin_meta child exit", function() return code ~= nil end)
        assert(code == 0, "plugin_meta child failed: " .. out)
        assert(out:find("PLUGIN_META_CHILD_OK", 1, true), "child output: " .. out)
        assert(out:find("does not match", 1, true),
            "expected the skip reasons in the debug log: " .. out)
        log.info("plugin_meta directory checks OK")
    end
end

log.info("plugin_meta OK")
shutdown()
