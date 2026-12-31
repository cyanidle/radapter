local mode, name, exe_dir, resolved = unpack(args)

if mode == "meta" then
    local found = find_plugin("radapter", name)
    assert(found, "find_plugin by type and name")
    local foundMeta = plugin_meta(found)
    assert(foundMeta.name == name and foundMeta.category == "radapter")
    assert(Bench == nil, "Bench is already registered")
    load_plugin(name)
    assert(Bench ~= nil, "loaded plugin did not register its worker: " .. name)
    local ok, err = pcall(load_plugin, found)
    assert(not ok and err:find("already loaded", 1, true), tostring(err))
    print("plugin-search check OK")
    shutdown()
elseif mode == "load" then
    load_plugin(name, 42, { greeting = "hello" })
    assert(test_plugin_args[1] == 42)
    assert(test_plugin_args[2].greeting == "hello")
    local meta = plugin_meta(resolved)
    assert(meta.name == "radapter_test_plugin", "name: " .. tostring(meta.name))
    assert(meta.category == "radapter", "category: " .. tostring(meta.category))
    assert(type(meta.arch) == "string" and meta.arch ~= "", "arch: " .. tostring(meta.arch))
    assert(type(meta.minor_version) == "number", "minor_version")
    local found = find_plugin("radapter", "radapter_test_plugin")
    assert(found, "find_plugin by category and name")
    local foundMeta = plugin_meta(found)
    assert(foundMeta.name == "radapter_test_plugin" and foundMeta.category == "radapter")
    assert(find_plugin("radapter", "no-such-plugin") == nil, "find_plugin by unknown name")
    assert(find_plugin("no-such-category") == nil, "find_plugin by unknown category")
    for _, alias in ipairs { name, resolved } do
        local ok, err = pcall(load_plugin, alias)
        assert(not ok and err:find("already loaded", 1, true), tostring(err))
    end
    local rows, err = Sql { type = "test", db = "x" }:Exec("hello"):await()
    assert(err == nil and rows[1][1] == "hello", "sql backend from plugin: " .. tostring(err))
    local can = CAN { plugin = "testcan", device = "x" }
    can:destroy()
    after(1000, function() error("Plugin worker did not emit") end)
    pipe(TestPlugin { delay = 1 }, function(msg)
        assert(msg.from_plugin == "Hello!")
        print("plugin-search check OK")
        shutdown()
    end)
else
    local ok, err = pcall(load_plugin, name)
    assert(not ok, "Unexpectedly loaded " .. name)
    local function norm(p) return (p:gsub("\\", "/")) end
    local normErr = norm(err)
    assert(normErr:find("Could not load " .. name .. " => ", 1, true), err)
    if mode == "missing" then
        for _, dir in ipairs { "/usr/lib/radapter/plugins", exe_dir, exe_dir .. "/plugins" } do
            assert(normErr:find(norm(dir) .. "/" .. name .. " => ", 1, true), err)
        end
    elseif mode == "invalid" then
        -- found a real library that is not a radapter plugin
        assert(normErr:find("no radapter plugin metadata", 1, true), err)
    elseif mode == "explicit_missing" then
        assert(not normErr:find("/usr/lib/radapter/plugins/", 1, true), err)
        assert(not normErr:find(norm(exe_dir) .. "/plugins/", 1, true), err)
    else
        error("Unknown mode: " .. mode)
    end
    print("plugin-search check OK")
    shutdown()
end
