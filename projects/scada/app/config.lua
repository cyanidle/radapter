local M = {}

local supported = {
    "ModbusMaster", "ModbusSlave",
    "TcpModbusDevice", "RtuModbusDevice", "TcpModbusServer", "RtuModbusServer",
    "RedisCache", "RedisStream",
    "Sql",
    "WebsocketServer", "WebsocketClient",
}

local pickable = {
    "ModbusMaster", "ModbusSlave",
    "RedisCache", "RedisStream",
    "Sql",
    "WebsocketServer", "WebsocketClient",
}

local default_config = {
    objects = {
        srv1 = { type = "TcpModbusServer", config = { host = "0.0.0.0", port = 5020 } },
        slave1 = { type = "ModbusSlave", config = {
            device = { ref = "srv1" }, slave_id = 1,
            registers = { holding = { status = { index = 0 }, setpoint = { index = 1 } } },
        } },
        dev1 = { type = "TcpModbusDevice", config = { host = "127.0.0.1", port = 5020 } },
        dev2 = { type = "TcpModbusDevice", config = { host = "127.0.0.1", port = 5020 } },
        master1 = { type = "ModbusMaster", config = {
            device = { ref = "dev1" }, slave_id = 1,
            registers = { holding = { status = { index = 0 } } },
        } },
        master2 = { type = "ModbusMaster", config = {
            device = { ref = "dev2" }, slave_id = 1,
            registers = { holding = { setpoint = { index = 1 } } },
        } },
        stream1 = { type = "RedisStream", config = { stream_key = "modbus:master1" } },
        stream2 = { type = "RedisStream", config = { stream_key = "modbus:master2" } },
    },
    pipes = {
        { from = "master1", to = "stream1" },
        { from = "master2", to = "stream2" },
    },
}

function M.defaults() return default_config end
function M.pickable() return pickable end

function M.schemas()
    local all = schema()
    local out = {}
    for _, name in ipairs(supported) do
        out[name] = assert(all[name], "missing schema for " .. name)
    end
    return out
end

local function has_visualization(config)
    local viz = config.visualization
    return viz and viz.root and viz.root.children and #viz.root.children > 0
end

function M.editor(view, schemas, config)
    local editor = require("scada.app.editor").new(view, schemas or M.schemas(), config or default_config)
    pipe(view, function(msg)
        if msg.hmi then editor:handle(msg.hmi)
        elseif msg.cfg then editor:handle(msg.cfg) end
    end)
    return editor
end

local function module_file(name)
    local rel = name:gsub("%.", "/")
    for tpl in package.path:gmatch("[^;]+") do
        local path = tpl:gsub("%?", rel)
        local f = io.open(path, "r")
        if f then
            f:close()
            return path
        end
    end
end

function M.open(autostart_runner)
    local schemas = M.schemas()
    local persist_ui = true
    for _, a in ipairs(args) do
        if a == "ui-no-persist" then persist_ui = false; break end
    end

    local view = QML {
        url = "../qml/Shell.qml",
        properties = {
            persistUi = persist_ui,
            custom_forms = {},
            home = os.getenv("HOME") or "/",
            qt_version = app_info().qt_version,
            github_url = "https://github.com/cyanidle/radapter",
        },
    }

    view { schemas = schemas, pickable = pickable }

    local editor = M.editor(view, schemas, default_config)

    local config_path = module_file("scada.app.config")
    local root = config_path and config_path:match("^(.*)/app/config%.lua$")
    local SELF = assert(root and root .. "/scada.lua", "scada: cannot locate scada.lua")
    local active = nil

    local function stop_runner()
        if not active then return end
        active.proc { shutdown = true }
        active.proc:destroy()
        active = nil
    end

    local function start_runner(config)
        stop_runner()
        local observe = has_visualization(config)
        local arguments = {}
        if observe then arguments[#arguments + 1] = "--tags" end
        arguments[#arguments + 1] = SELF
        arguments[#arguments + 1] = "run-stdin"

        local proc = Process {
            program = app_info().executable,
            arguments = arguments,
            binary = { framing = "slip", protocol = "msgpack" },
        }
        active = { proc = proc, config = config, observe = observe }
        view { run_state = "starting" }

        pipe(proc, function(msg)
            if msg.log ~= nil then view { log = msg.log }
            elseif msg.tag ~= nil then view { tag = msg.tag } end
        end)

        pipe(proc.events, function(ev)
            if ev.started then
                view { run_state = "running" }
                proc { config = active.config, observe = active.observe }
            elseif ev.finished then
                local how = ev.signal and "signal" or ("code " .. tostring(ev.exit_code))
                view { run_state = "exited(" .. how .. ")" }
            elseif ev.stderr then
                view { log = { level = "warn", category = "runner.boot", msg = tostring(ev.stderr) } }
            end
        end)
    end

    pipe(view, function(msg)
        if msg.run then
            start_runner(editor:to_config())
        elseif msg.stop then
            stop_runner()
        elseif msg.send_to and active then
            active.proc { send_to = msg.send_to, msg = msg.msg }
        elseif msg.save_file then
            local path = msg.save_file
            local ok, err = pcall(require("declare").save, { path = path, config = editor:to_config() })
            if ok then
                view { save_ok = path }
                log.info("Saved project to {}", path)
            else
                view { save_err = path, save_msg = tostring(err) }
                log.error("Failed to save {}: {}", path, err)
            end
        elseif msg.open_file then
            local path = msg.open_file
            local ok, cfg = pcall(require("declare").load, { path = path })
            if ok then
                editor:load(cfg)
                view { open_ok = path }
                log.info("Loaded project from {}", path)
            else
                view { open_err = path, open_msg = tostring(cfg) }
                log.error("Failed to open {}: {}", path, cfg)
            end
        elseif msg.new_file then
            editor:load({})
        end
    end)

    if autostart_runner then
        after(200, function() start_runner(default_config) end)
    end
end

return M
