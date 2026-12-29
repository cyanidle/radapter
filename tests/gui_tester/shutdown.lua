-- radapter.shutdown() called from QML ends the run cooperatively and the
-- process exits 0. Run with --gui (offscreen).

local os = require "os"

local qt = QML_Tester()

after(10000, function()
    log.error("gui_shutdown timed out")
    os.exit(1)
end)

local view = QML { url = "./Shutdown.qml" }
qt:wait(200)
log.info("gui_shutdown OK, asking the view to shut down")
view { stop = true }
-- the QML handler shuts the instance down; the watchdog above fails the test
-- if it never happens
