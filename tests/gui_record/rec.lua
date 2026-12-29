local os = require "os"

local qt = QML_Tester()
after(10000, function() log.error("rec child timed out"); os.exit(1) end)

local view = QML { url = "./Page.qml" }
pipe(view, function(msg)
    if msg.clicked then log("CHILD CLICKED " .. tostring(msg.clicked)) end
end)
qt:wait(400)
qt:click_item("btn")
qt:wait(300)
qt:click_item("btn")
qt:wait(300)
log "CHILD RECORDED"
shutdown(300)
