local M = {}

function M.schema()
    local all = schema()
    return all.TestWorker or {}
end

function M.open()
    local view = QML {
        url = "../qml/View.qml",
        properties = { persistUi = false, formSchema = M.schema() },
    }
    view { title = "skeleton" }
    pipe(view, function(msg)
        if msg.quit then shutdown() end
        if msg.config then
            log.info("apply: {}", json_encode(msg.config))
            view { saved = json_encode(msg.config) }
        end
    end)
end

return M
