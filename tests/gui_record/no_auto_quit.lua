local os = require "os"

after(10000, function() log.error("no_auto_quit child timed out"); os.exit(1) end)

local view = QML { url = "./Page.qml" }
after(400, function() view { close = true } end)
after(1200, function()
    log "STILL RUNNING"
    shutdown(200)
end)
