local os = require "os"

after(6000, function() log.error("auto_quit child timed out"); os.exit(1) end)

local view = QML { url = "./Page.qml" }
after(400, function() view { close = true } end)
