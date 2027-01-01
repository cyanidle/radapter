local os = require "os"

local EXE = app_info().executable
local src = debug.getinfo(1, "S").source
local dir = src:match("^@(.*)/[^/]+$") or "."
local SCRIPT = dir .. "/../projects/scada/scada.lua"

local proc = Process {
    program = EXE,
    arguments = {SCRIPT, "run-stdin"},
    binary = {framing = "slip", protocol = "msgpack"},
}

local config = { objects = { probe = { type = "TestWorker", config = { delay = 1000 } } } }
local built = 0
local seen = {}

pipe(proc, function(msg)
    local entry = msg.log
    if not entry then
        return
    end
    seen[#seen + 1] = entry.msg
    if entry.level == "E" then
        log.error("scada runner error: {}", entry.msg)
        os.exit(1)
    end
    if entry.msg:find("built 1 object") then
        built = built + 1
        if built == 1 then
            proc {config = config}
        else
            log.info("scada runner built and replaced the received config")
            shutdown()
        end
    end
end)

pipe(proc.events, function(ev)
    if ev.started then
        proc {config = config}
    end
end)

after(5000, function()
    log.error("scada runner did not build the config twice; log: {}", table.concat(seen, " | "))
    os.exit(1)
end)
