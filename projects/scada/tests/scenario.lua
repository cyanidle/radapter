local M = {}

function M.config_flow(qt)
    qt:click_item("addWorkerBtn")
    qt:wait(300)
    qt:click_item("addWorkerBtn")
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
