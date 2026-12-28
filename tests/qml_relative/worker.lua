-- The QML worker resolves a relative url against this script's directory, not
-- the cwd. Run with --gui (offscreen).

local qt = QML_Tester()
local view = QML { url = "./Page.qml" }
qt:wait(300)
assert(view, "window created")
log.info("qml_relative gui OK")
shutdown()
