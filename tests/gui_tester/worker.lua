-- The QML_Tester worker in its own right: window selection, item lookup,
-- property reads/writes, mouse/keyboard/wheel injection, screenshots, input
-- recording + replay, the GUI model round-trip and (under --tags) the tag view.
-- Run with --gui (offscreen); --tags enables the tag assertions.

local os = require "os"
local lfs = require "lfs"

local qt = QML_Tester()

after(20000, function()
    log.error("gui_tester timed out")
    os.exit(1)
end)

local function expect_err(pattern, fn)
    local ok, err = pcall(fn)
    assert(not ok, "expected an error containing '" .. pattern .. "'")
    err = tostring(err)
    assert(err:find(pattern, 1, true), "error '" .. err .. "' does not contain '" .. pattern .. "'")
end

-- before any QML view exists
expect_err("no QML window", function() qt:click(1, 1) end)
expect_err("no current item", function() return qt:prop("text") end)
expect_err("no current item", function() qt:set_prop("text", "x") end)
expect_err("not recording", function() return qt:record_stop() end)

local view = QML { url = "./Page.qml" }
qt:wait(400)

local wins = qt:windows()
assert(#wins == 1 and wins[1] == "tester page", "windows: " .. json_encode(wins))
local visible = qt:visible_windows()
assert(#visible == 1 and visible[1] == "tester page", "visible windows: " .. json_encode(visible))

-- lookup and properties
assert(qt:find("probe"), "probe is found")
assert(not qt:find("nothing"), "a missing item is not found")
local dups = qt:find_all("dup")
assert(#dups == 2, "two dup items: " .. #dups)
assert(qt:prop("text") == "init", "current item property: " .. tostring(qt:prop("text")))
assert(qt:prop("probe", "count") == 0, "named item property")
qt:set_prop("text", "changed")
assert(qt:prop("probe", "text") == "changed", "set current item property")
qt:set_prop("probe", "count", 7)
assert(qt:prop("count") == 7, "set named item property")
expect_err("item 'ghost' not found", function() return qt:prop("ghost", "text") end)
expect_err("item 'ghost' not found", function() qt:set_prop("ghost", "text", 1) end)
expect_err("item 'ghost' not found", function() return qt:center("ghost") end)
expect_err("item 'ghost' not found", function() qt:click_item("ghost") end)

local centre = qt:center("area")
assert(type(centre[1]) == "number" and type(centre[2]) == "number", "center returns two numbers")
local cur = qt:center()
assert(type(cur[1]) == "number" and type(cur[2]) == "number", "center of the current item")

-- mouse events
qt:click(100, 100)
assert(qt:prop("probe", "clicks") == 1, "left click")
assert(qt:prop("probe", "lastBtn") == 1, "left button id")
qt:click(100, 100, "right")
assert(qt:prop("probe", "clicks") == 2 and qt:prop("probe", "lastBtn") == 2, "right click")
qt:click(100, 100, "middle")
assert(qt:prop("probe", "clicks") == 3 and qt:prop("probe", "lastBtn") == 4, "middle click")
qt:dblclick(100, 100)
qt:press(50, 60, "right")
assert(qt:prop("probe", "presses") >= 1, "press")
qt:release(50, 60, "right")
assert(qt:prop("probe", "releases") >= 1, "release")
qt:move(70, 80)
assert(qt:prop("area", "containsMouse"), "move enters the area")
assert(math.abs(qt:prop("area", "mouseX") - 70) < 2 and math.abs(qt:prop("area", "mouseY") - 80) < 2,
    "hover move position: " .. tostring(qt:prop("area", "mouseX")) .. "," .. tostring(qt:prop("area", "mouseY")))
qt:press(70, 80)
qt:move(90, 100)
assert(qt:prop("probe", "moves") > 0, "drag move")
assert(math.abs(qt:prop("probe", "mx") - 90) < 2 and math.abs(qt:prop("probe", "my") - 100) < 2,
    "drag move position: " .. tostring(qt:prop("probe", "mx")) .. "," .. tostring(qt:prop("probe", "my")))
qt:release(90, 100)
qt:wheel(100, 100, 120)
assert(qt:prop("probe", "wheel") == 120, "wheel: " .. tostring(qt:prop("probe", "wheel")))
local clicks_before = qt:prop("probe", "clicks")
qt:click_item("area")
assert(qt:prop("probe", "clicks") == clicks_before + 1, "click_item by name")
assert(qt:find("area"), "area found")
qt:click_item()
assert(qt:prop("probe", "clicks") == clicks_before + 2, "click_item on the current item")

-- keyboard events (the MouseArea has focus)
qt:key_click("A")
assert(qt:prop("probe", "keys") == 1, "key press count: " .. tostring(qt:prop("probe", "keys")))
assert(qt:prop("probe", "lastKey") == 65, "A key code: " .. tostring(qt:prop("probe", "lastKey")))
qt:key_click("return")
assert(qt:prop("probe", "lastKey") == 0x01000004, "Return key code: " .. tostring(qt:prop("probe", "lastKey")))
qt:key_click("F5")
assert(qt:prop("probe", "lastKey") == 0x01000034, "F5 key code: " .. tostring(qt:prop("probe", "lastKey")))
qt:key_click(66)
assert(qt:prop("probe", "lastKey") == 66, "raw key code")
qt:key_click("A", "shift", "ctrl")
local mods = qt:prop("probe", "lastMods")
assert(mods > 0, "modifiers applied: " .. tostring(mods))
qt:key_press("B")
assert(qt:prop("probe", "lastKey") == 66, "key_press")
local keys_before = qt:prop("probe", "keys")
qt:key_release("B")
assert(qt:prop("probe", "keyreleases") >= 1, "key_release")
assert(qt:prop("probe", "keys") == keys_before, "release does not add a press")
expect_err("unknown key name", function() qt:key_click("nosuchkey") end)

-- typing into the focused TextInput
qt:click_item("input")
qt:type("abc")
qt:type("\t")
qt:type("\b")
local typed = qt:prop("probe", "inputText")
assert(typed == "ab", "typed text: " .. tostring(typed))

-- screenshots
local dir = os.tmpname()
os.remove(dir)
assert(lfs.mkdir(dir), "cannot mkdir " .. dir)
local shot = dir .. "/shot.png"
assert(qt:screenshot(shot), "screenshot succeeds")
local attr = lfs.attributes(shot)
assert(attr and attr.size > 0, "screenshot file is not empty")
qt:screenshot(dir .. "/missing/shot.png")

-- recording, radapter.note and replay
qt:record_start()
qt:click(300, 200)
qt:key_click("C")
qt:move(200, 150)
qt:wheel(300, 200, -120)
view { note = "first" }
qt:wait(200)
view { note = "second" }
qt:wait(200)
local events = qt:record_stop()
assert(type(events) == "table" and #events > 0, "recorded events")
local kinds = {}
for _, ev in ipairs(events) do kinds[ev.type] = true end
for _, kind in ipairs({ "mousePress", "mouseRelease", "keyPress", "keyRelease", "mouseMove", "wheel", "note" }) do
    assert(kinds[kind], "recorded event type " .. kind .. ": " .. json_encode(kinds))
end
local recorded_json = json_encode(events)
assert(recorded_json:find('"note"', 1, true), "notes are in the recording")

local clicks = qt:prop("probe", "clicks")
qt:replay_data(recorded_json, 10.0)
assert(qt:prop("probe", "clicks") > clicks, "replaying the recording clicks again")

local replay_path = dir .. "/events.json"
do
    local f = assert(io.open(replay_path, "w"))
    f:write(json_encode({
        { t = 0, type = "mousePress", x = 100, y = 100, btn = "right" },
        { t = 5, type = "mouseRelease", x = 100, y = 100, btn = "right" },
        { t = 10, type = "screenshot", path = dir .. "/replayed.png" },
        { t = 15, type = "unknown_event" },
    }))
    f:close()
end
clicks = qt:prop("probe", "clicks")
qt:replay(replay_path, 10.0)
assert(qt:prop("probe", "clicks") == clicks + 1, "replay from a file")
local replayed = lfs.attributes(dir .. "/replayed.png")
assert(replayed and replayed.size > 0, "a screenshot event grabs the window")
expect_err("not a JSON array", function() qt:replay_data("{}") end)
expect_err("cannot open", function() qt:replay(dir .. "/missing.json") end)

qt:process_events()
qt:wait(10)
qt:gc()

-- a second window and window selection
local view2 = QML { url = "./Win2.qml" }
qt:wait(300)
local both = qt:windows()
assert(#both == 2, "two windows: " .. json_encode(both))
qt:set_window("second")
assert(qt:find("second_item"), "an item in the second window")
assert(qt:prop("value") == 7, "property in the second window")
qt:set_window(0)
expect_err("no current item", function() return qt:prop("text") end)
qt:set_window(1)
assert(qt:find("second_item"), "select by index")
expect_err("out of range", function() qt:set_window(99) end)
expect_err("no window matching", function() qt:set_window("nothing like this") end)

-- inline QML source
local inline = QML [[
import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    visible: true
    width: 120
    height: 80
    title: "inline window"
    Item { objectName: "inline_item"; property int answer: 42 }
}
]]
qt:wait(200)
local titles = qt:windows()
assert(#titles == 3, "three windows: " .. json_encode(titles))
assert(qt:find("inline_item"), "inline view item")
assert(qt:prop("answer") == 42, "inline view property")

-- the GUI model: Lua -> QML -> Lua round-trip
local msgs = {}
pipe(view, function(msg) msgs[#msgs + 1] = msg end)
view { fromLua = 33 }
local got_lua
for _ = 1, 50 do
    got_lua = qt:prop("probe", "gotFromLua")
    if got_lua then break end
    qt:wait(50)
end
assert(got_lua, "the view received the Lua message")
assert(qt:prop("probe", "fromLuaValue") == 33, "the payload value")
local saw_regs, saw_ping, saw_root
for _ = 1, 50 do
    for _, msg in ipairs(msgs) do
        if msg.regs and msg.regs.enable == 33 then saw_regs = true end
        if msg.regs and msg.regs.ping == 1 then saw_ping = true end
        if msg.rootValue == "written" then saw_root = true end
    end
    if saw_regs and saw_ping and saw_root then break end
    qt:wait(50)
end
assert(saw_regs, "a nested model write is wrapped with its branch path: " .. json_encode(msgs))
assert(saw_ping, "branch.send emits through the path: " .. json_encode(msgs))
assert(saw_root, "a top-level model write arrives flat: " .. json_encode(msgs))

-- tags view (the suite passes --tags)
if tags then
    local PORT = 18211
    local server = WebsocketServer { port = PORT, name = "tg.srv" }
    local client = WebsocketClient { url = "ws://127.0.0.1:" .. PORT, name = "tg.cli" }
    pipe(client.events, function(ev)
        if ev.state == "ConnectedState" then
            client { t1 = "hello", nested = { x = 1 }, list = { 10, 20 } }
            after(100, function() server { t1 = "broadcast" } end)
        end
    end)
    local tag_val
    for _ = 1, 50 do
        if qt:prop("probe", "tagT1") == "broadcast" and qt:prop("probe", "tagQ1") == "good"
            and qt:prop("probe", "tagT2") == "1" then
            tag_val = qt:prop("probe", "tagT1")
            break
        end
        qt:wait(100)
    end
    assert(tag_val == "broadcast", "the tag view updated: " .. tostring(qt:prop("probe", "tagT1"))
        .. " / " .. tostring(qt:prop("probe", "tagQ1")) .. " / " .. tostring(qt:prop("probe", "tagT2")))
end

log.info("gui_tester OK")

-- radapter.shutdown() from QML ends the run cooperatively
view { fromLua = 1 }
view { note = "shutdown" }
after(100, function()
    -- the page has no shutdown handler; the script asks for it directly
end)
shutdown(200)
