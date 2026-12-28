-- A relative QML url resolves against the Lua script file, not the cwd: this
-- script runs from the build directory and still finds its sibling Page.qml.

local PORT = 18202

local page = QmlPage { url = "./Page.qml", title = "relative page" }
local http = HttpServer { port = PORT }
http:Route("/", page:CreateHttpHandler())

local client = Http { base_url = "http://127.0.0.1:" .. PORT, response_format = "text" }

after(200, function()
    local index = client:Get("/"):await()
    assert(index.status == 200, "index status: " .. tostring(index.status))
    assert(index.body:find('__qc.create("Page"', 1, true),
        "the component is named after the resolved file: " .. tostring(index.body))

    local js = client:Get("/app.js"):await()
    assert(js.status == 200, "app.js status: " .. tostring(js.status))
    assert(js.body:find('__qc.def("Page"', 1, true), "the sibling Page.qml is compiled")
    assert(js.body:find('root["title"]', 1, true), "bare property reads are qualified")

    log.info("qml_relative test OK")
    shutdown()
end)

after(10000, function()
    log.error("qml_relative test timed out")
    os.exit(1)
end)
