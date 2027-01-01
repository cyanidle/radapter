package.path = SCRIPT_DIR .. "/../?.lua;" .. package.path

local declare = require "declare"
local counter = require "_skeleton.model.counter"

local modes = {
    config = function() require "_skeleton.app.config".open() end,
    run = function() require "_skeleton.app.run".start(args[2] or "config.json") end,
    test = function() require "_skeleton.app.test".run(args[2]) end,
    demo = function()
        local c = counter.new { step = 2 }
        c:add(3)
        log.info("demo: value {}", c:get())
        shutdown()
    end,
}

local mode = args[1] or "config"
local entry = assert(modes[mode], "unknown mode '" .. mode .. "'")
entry()
