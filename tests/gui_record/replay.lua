local os = require "os"

after(8000, function() log.error("replay child timed out"); os.exit(1) end)

local view = QML { url = "./Page.qml" }
pipe(view, function(msg)
    if msg.clicked then log("CHILD CLICKED " .. tostring(msg.clicked)) end
end)
