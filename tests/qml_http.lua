-- QML over HTTP: a QmlPage worker compiles a QML component with the engine's
-- own qmlcore and serves it as a browser page — the page bootstrap, the
-- compiled component and the qmlcore runtime (Qt resource) — mounted on an
-- HttpServer prefix route, with everything else 404. The worker needs no GUI:
-- it compiles QML, it never instantiates it, so a headless build serves it too.

local os = require "os"

local PORT = 18201

local dir = os.tmpname()
os.remove(dir)
local lfs = require "lfs"
assert(lfs.mkdir(dir), "cannot mkdir " .. dir)
local path = dir .. "/Page.qml"
local f = assert(io.open(path, "w"))
f:write([[
import QtQuick 2.15;

Item {
    id: root;
    property string title: "hello page";
    signal ping;

    function greet() {
        return title + "!";
    }

    Text { text: root.greet(); }
}
]])
f:close()

local page = QmlPage { url = path, title = "test page" }
local http = HttpServer { port = PORT }
http:Route("/", page:CreateHttpHandler())

-- a shell page hosting panels: ?panel=<name> shows one of them, quoted as a JS string
local shell = QmlPage { url = path, views = { nav = "nav" } }
local shellHttp = HttpServer { port = PORT + 2 }
shellHttp:Route("/", shell:CreateHttpHandler())
local shellClient = Http { base_url = "http://127.0.0.1:" .. (PORT + 2), response_format = "text" }

local client = Http { base_url = "http://127.0.0.1:" .. PORT, response_format = "text" }

after(300, function()
    local index = client:Get("/"):await()
    assert(index.status == 200, "index status: " .. tostring(index.status))
    assert(index.body:find("__qc.create(\"Page\"", 1, true),
        "index bootstraps the component: " .. tostring(index.body))
    assert(index.body:find("<title>test page</title>", 1, true), "the page title is used: " .. tostring(index.body))

    local js = client:Get("/app.js"):await()
    assert(js.status == 200, "app.js status: " .. tostring(js.status))
    assert(js.body:find("__qc.def(\"Page\"", 1, true), "app.js is the compiled component")
    assert(js.body:find("root[\"title\"]", 1, true), "bare property reads are qualified")

    local runtime = client:Get("/qmlcore/runtime.js"):await()
    assert(runtime.status == 200 and runtime.body:find("bind: function", 1, true),
        "runtime ships from the Qt resource")

    local miss = client:Get("/nope"):await()
    assert(miss.status == 404, "an unknown path under the prefix is 404: " .. tostring(miss.status))

    local detached = shellClient:Get("/?panel=nav"):await()
    assert(detached.status == 200, "panel page status: " .. tostring(detached.status))
    assert(detached.body:find('page.set("panel", "nav");', 1, true),
        "a hosted panel mounts as a quoted JS string: " .. tostring(detached.body))

    log.info("qml_http test OK")
    shutdown()
end)

after(10000, function()
    log.error("qml_http test timed out")
    os.exit(1)
end)
