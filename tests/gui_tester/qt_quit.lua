-- Qt.quit() from QML must shut radapter down cooperatively (exit 0) instead of
-- killing the process through Qt's default behaviour. Run with --gui.

local os = require "os"

after(10000, function()
    log.error("gui_qt_quit timed out")
    os.exit(1)
end)

QML [[
import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    visible: true
    width: 120
    height: 80
    Component.onCompleted: Qt.quit()
}
]]
log.info("gui_qt_quit asked Qt.quit()")
