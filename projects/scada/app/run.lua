local declare = require "declare"

local M = {}

local function has_visualization(config)
    local viz = config.visualization
    return viz and viz.root and viz.root.children and #viz.root.children > 0
end

function M.open_hmi(viz, who)
    if not has_visualization(viz) then return end
    if tags then
        QML { url = "../hmi/Hmi.qml", properties = { visualization = viz } }
        log.info("{}: opened HMI visualization window", who)
    else
        log.warn("{}: visualization present but --tags not enabled; skipping HMI", who)
    end
end

function M.stdin()
    local link = STDIO { framing = "slip", protocol = "msgpack" }

    log.set_handler(function(entry) link { log = entry } end)

    local built, ctl = nil, nil

    pipe(link, function(msg)
        if msg.shutdown then
            log.info("runner: shutdown requested by configurator")
            shutdown()
        elseif msg.config ~= nil then
            if ctl then
                ctl.stop():await()
                log.info("runner: stopped the previous config")
            end
            local config = msg.config
            built, ctl = declare.build(config)
            local n = 0
            for _ in pairs(built) do n = n + 1 end
            log.info("runner: built {} object(s) from received config", n)

            local viz = config.visualization
            if viz and viz.root and viz.root.children and #viz.root.children > 0 then
                if msg.observe then
                    if tags then
                        pipe(tags.changed, function(ev) link { tag = ev } end)
                        log.info("runner: streaming live tags to the configurator")
                    else
                        log.warn("runner: observe requested but --tags not enabled")
                    end
                else
                    M.open_hmi(viz, "runner")
                end
            end
        elseif msg.send_to then
            local w = built and built[msg.send_to]
            if w then w(msg.msg)
            else log.warn("runner: send_to: unknown worker '{}'", msg.send_to) end
        end
    end)

    pipe(link.events, function(ev)
        if ev.closed then
            log.info("runner: stdin closed; shutting down")
            shutdown()
        end
    end)

    log.info("runner: ready, waiting for config")
end

function M.start(path)
    path = assert(path, "usage: scada.lua run <config.json>")
    local cfg = declare.load { path = path }
    local built, ctl = declare.build(cfg)
    on_shutdown(function() ctl.stop() end)
    local n = 0
    for _ in pairs(built) do n = n + 1 end
    log.info("scada: built {} object(s) from {}", n, path)
    M.open_hmi(cfg.visualization, "scada")
end

return M
