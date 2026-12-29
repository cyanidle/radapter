-- A QML view with an Item root (no Window): items are findable, but window
-- operations refuse with an explanation. Run with --gui (offscreen).

local os = require "os"

local qt = QML_Tester()

after(10000, function()
    log.error("gui_item_root timed out")
    os.exit(1)
end)

local view = QML { url = "./ItemRoot.qml" }
qt:wait(200)
assert(qt:find("itemroot"), "the item root is found")
assert(qt:prop("label") == "root item", "item root property: " .. tostring(qt:prop("label")))
qt:set_prop("label", "changed")
assert(qt:prop("label") == "changed", "item root property set")
local ok, err = pcall(function() qt:click(1, 1) end)
assert(not ok and tostring(err):find("requires a QQuickWindow root", 1, true),
    "a window operation on an item root explains itself: " .. tostring(err))
local ok2, err2 = pcall(function() return qt:screenshot("/tmp/should-not-exist.png") end)
assert(not ok2 and tostring(err2):find("QQuickWindow root", 1, true),
    "screenshots need a window: " .. tostring(err2))
ok, err = pcall(function() qt:set_window(0) end)
assert(not ok and tostring(err):find("out of range", 1, true),
    "no windows to select: " .. tostring(err))

log.info("gui_item_root OK")
shutdown()
