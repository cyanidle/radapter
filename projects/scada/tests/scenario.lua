local M = {}

local function drag(qt, from, to, steps, hold)
    local a = qt:center(from)
    local b = qt:center(to)
    qt:press(math.floor(a[1]), math.floor(a[2]))
    qt:wait(100)
    for s = 1, steps do
        qt:move(math.floor(a[1] + (b[1] - a[1]) * s / steps),
                math.floor(a[2] + (b[2] - a[2]) * s / steps))
        qt:wait(hold or 60)
    end
    qt:release(math.floor(b[1]), math.floor(b[2]))
    qt:wait(400)
end

function M.config_flow(qt)
    qt:click_item("addWorkerBtn")
    qt:wait(300)
    qt:click_item("addWorkerBtn")
    qt:wait(400)

    drag(qt, "nub_modbusMaster1", "card_modbusMaster2", 6)
    qt:click_item("pipe_connect")
    qt:wait(400)

    qt:click_item("tab_Visualization")
    qt:wait(500)
    qt:click_item("pal_Gauge")
    qt:wait(350)
    qt:click_item("pal_InfoDisplay")
    qt:wait(400)

    local state = json_decode(qt:prop("hmiEditor", "stateText"))
    local layout = json_decode(qt:prop("hmiEditor", "layoutText"))
    local gauge = layout[state.viz.root.children[1].id]
    local info = layout[state.viz.root.children[2].id]

    qt:click(math.floor(gauge.x + gauge.w / 4), math.floor(gauge.y + gauge.h / 4))
    qt:wait(300)

    qt:press(math.floor(gauge.x + gauge.w), math.floor(gauge.y + gauge.h / 2))
    qt:wait(120)
    qt:move(math.floor(info.x + info.w / 2), math.floor(info.y + info.h / 2))
    qt:wait(120)
    qt:release(math.floor(info.x + info.w / 2), math.floor(info.y + info.h / 2))
    qt:wait(400)
end

return M
