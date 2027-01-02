package.path = SCRIPT_DIR .. "/../../?.lua;" .. package.path
args = { "config", "ui-no-persist" }

local qt = QML_Tester()
require("scada.app.config").open(false)
qt:wait(1000)

local function model() return json_decode(qt:prop("configurator", "lastJson")) end
local function names()
    local out = {}
    for k in pairs(model().objects) do out[#out + 1] = k end
    table.sort(out)
    return table.concat(out, ",")
end

assert(names() == "dev1,dev2,master1,master2,slave1,srv1,stream1,stream2",
    "the model pushes the default project: " .. names())
assert(qt:prop("configurator", "runReady") == true, "the default project is complete")

qt:click_item("card_master1")
qt:wait(400)
assert(qt:prop("nameField", "text") == "master1", "the form shows the edited worker")

qt:click_item("nameField")
qt:wait(150)
qt:key_click("A", "ctrl")
qt:type("plcM1")
qt:wait(500)
assert(model().objects.plcM1 ~= nil and model().objects.master1 == nil,
    "a rename goes through the model: " .. names())
assert(model().pipes[1].from == "plcM1", "a rename rewrites the pipes: " .. json_encode(model().pipes))

qt:click_item("field_slave_id")
qt:wait(150)
qt:key_click("A", "ctrl")
qt:type("7")
qt:key_click("Return")
qt:wait(500)
assert(model().objects.plcM1.config.slave_id == 7,
    "a field edit reaches the model: " .. json_encode(model().objects.plcM1.config))

qt:click_item("addWorkerBtn")
qt:wait(500)
assert(model().objects.modbusMaster1 ~= nil, "Add creates a worker in the model: " .. names())
assert(qt:prop("configurator", "runReady") == false, "an incomplete worker blocks the run")

local a = qt:center("nub_plcM1")
local b = qt:center("card_modbusMaster1")
qt:press(math.floor(a[1]), math.floor(a[2]))
qt:wait(120)
for s = 1, 6 do
    qt:move(math.floor(a[1] + (b[1] - a[1]) * s / 6), math.floor(a[2] + (b[2] - a[2]) * s / 6))
    qt:wait(60)
end
qt:release(math.floor(b[1]), math.floor(b[2]))
qt:wait(400)
assert(qt:find("pipe_connect"), "dropping the nub on a worker opens the directive popup")
qt:click_item("pipe_connect")
qt:wait(500)
assert(#model().pipes == 3 and model().pipes[3].to == "modbusMaster1",
    "the nub drag creates a pipe: " .. json_encode(model().pipes))

qt:click_item("tab_Visualization")
qt:wait(500)
assert(qt:find("hmiEditor"), "the tab shows the visual editor")
qt:click_item("tabout_Visualization")
qt:wait(800)
assert(#qt:visible_windows() == 2, "the panel opens in its own window: " .. json_encode(qt:visible_windows()))
qt:click_item("redockBtn")
qt:wait(700)
assert(#qt:visible_windows() == 1, "Dock back returns the panel: " .. json_encode(qt:visible_windows()))
assert(qt:find("hmiEditor"), "the editor is back in the main window")

qt:click_item("tab_Runner")
qt:wait(400)
qt:click_item("tab_Configurator")
qt:wait(400)

qt:click_item("del_modbusMaster1")
qt:wait(500)
assert(model().objects.modbusMaster1 == nil, "the ✕ removes the worker from the model")
assert(#model().pipes == 2, "removing a worker drops its pipes: " .. json_encode(model().pipes))

print("scada ui: ok")
shutdown()
