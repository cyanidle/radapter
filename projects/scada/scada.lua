package.path = SCRIPT_DIR .. "/../?.lua;" .. package.path

local modes = {
    config = function() require("scada.app.config").open(false) end,
    debug = function() require("scada.app.config").open(true) end,
    run = function() require("scada.app.run").start(args[2]) end,
    ["run-stdin"] = function() require("scada.app.run").stdin() end,
    test = function() require("scada.app.test").run(args[2], args[3]) end,
    logic = function()
        require("scada.tests.logic")
        shutdown()
    end,
}

local mode = args[1] or "config"
local entry = modes[mode]
if not entry then
    error("unknown mode '" .. mode .. "'. Usage: scada.lua [config|debug|run <path>|test <name>|logic]")
end
entry()
