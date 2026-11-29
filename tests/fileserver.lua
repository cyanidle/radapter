-- FileServer worker test: serves a throwaway directory and checks what a
-- browser would get — the index document, a static file with its content type,
-- a directory URL falling back to its index, 404 for a missing file, 405 for a
-- non-GET method, and 403 for a path that escapes the served root. Exits 0
-- with "FileServer test OK", exits 1 on timeout/failure.
--
-- Run with:
--   build/bin/radapter tests/fileserver.lua

local os = require "os"

local PORT = 18098

-- a throwaway webroot: an index, one script file, one subdirectory with its
-- own index. os.tmpname() only invents a name, so the directory is ours.
local root = os.tmpname()
os.remove(root)
local lfs = require "lfs"
assert(lfs.mkdir(root), "cannot mkdir " .. root)
assert(lfs.mkdir(root .. "/sub"), "cannot mkdir " .. root .. "/sub")
local function write(path, text)
    local file = assert(io.open(path, "w"))
    file:write(text)
    file:close()
end
write(root .. "/index.html", "<html>fs test index</html>")
write(root .. "/app.js", "// fs test script")
write(root .. "/sub/index.html", "<html>fs sub index</html>")

local server = FileServer { port = PORT, root = root }

local checks = {
    index = true,
    file = true,
    subdirectory = true,
    missing = true,
    method = true,
    traversal = true,
}

local function pass(name)
    assert(checks[name], "unexpected/duplicate pass: " .. name)
    checks[name] = nil
    log.info("PASS: {}", name)
    if next(checks) == nil then
        log.info("FileServer test OK")
        shutdown()
    end
end

after(10000, function()
    local missing = {}
    for k in pairs(checks) do missing[#missing + 1] = k end
    log.error("FileServer test FAILED, missing: {}", missing)
    os.exit(1)
end)

local http = Http { base_url = "http://127.0.0.1:" .. PORT, response_format = "text" }

-- the requests, one fiber: each pass() clears a check, the last one shuts down
after(200, function()
    local r = http:Get("/"):await()
    assert(r.status == 200, "index status: " .. tostring(r.status))
    assert(r.body and r.body:find("fs test index", 1, true), "index body: " .. tostring(r.body))
    pass("index")

    local f = http:Get("/app.js"):await()
    assert(f.status == 200, "file status: " .. tostring(f.status))
    assert(f.body == "// fs test script", "file body: " .. tostring(f.body))
    local ctype = f.headers and (f.headers["Content-Type"] or f.headers["content-type"])
    assert(ctype and tostring(ctype):find("application/javascript", 1, true),
        "file content type: " .. tostring(ctype))
    pass("file")

    local s = http:Get("/sub/"):await()
    assert(s.status == 200, "subdirectory status: " .. tostring(s.status))
    assert(s.body and s.body:find("fs sub index", 1, true),
        "subdirectory must fall back to its index: " .. tostring(s.body))
    pass("subdirectory")

    local m = http:Get("/nope"):await()
    assert(m.status == 404, "missing file status: " .. tostring(m.status))
    pass("missing")

    local p = http:Post("/", { a = 1 }):await()
    assert(p.status == 405, "POST must be rejected with 405: " .. tostring(p.status))
    pass("method")

    -- a path that escapes the root must be refused before anything is opened.
    -- A literal /../.. is normalized away by HTTP clients (Qt's QUrl removes
    -- dot segments before sending), so what actually reaches a server with
    -- the escape intact is the percent-encoded slash — and that must be the
    -- 403 branch, not a resolved /etc/passwd lookup.
    local t = http:Get("/..%2Fetc%2Fpasswd"):await()
    assert(t.status == 403, "traversal must be rejected with 403: " .. tostring(t.status))
    assert(t.body and t.body:find("escapes the served root", 1, true),
        "traversal body: " .. tostring(t.body))
    pass("traversal")
end)
