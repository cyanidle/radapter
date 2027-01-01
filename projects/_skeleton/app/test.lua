local M = {}

function M.run(name)
    local mod = require("_skeleton.tests." .. (name or "logic"))
    if type(mod) == "function" then mod() end
    log.info("skeleton: tests passed")
    shutdown()
end

return M
