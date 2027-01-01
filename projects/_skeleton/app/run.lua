local M = {}

function M.start(path)
    local cfg = json_decode(assert(io.open(path, "r")):read("*a"))
    local built, ctl = declare.build(cfg)
    on_shutdown(function() ctl.stop() end)
    local n = 0
    for _ in pairs(built) do n = n + 1 end
    log.info("skeleton: built {} object(s) from {}", n, path)
end

return M
