-- HttpServer worker test: serves a throwaway directory and checks what a
-- browser would get — the index document, a static file with its content type,
-- a directory URL falling back to its index, 404 for a missing file, 405 for a
-- non-GET method, HEAD answered with headers and no body, and 403 for a path
-- that escapes the served root (against a real file placed outside it). Lua
-- routes are checked on top: a handler receives the request table and answers
-- with {status, content_type, body} or a plain string.
-- Exits 0 with "HttpServer test OK", exits 1 on timeout/failure.
--
-- Run with:
--   build/bin/radapter tests/httpserver.lua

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
-- a file OUTSIDE the served root, next to it in the same parent directory
local marker = root .. "-outside.txt"
write(marker, "fs marker outside the root")

local server = HttpServer { port = PORT, root = root }

-- a Lua route: json answered from the request the worker hands over, and a
-- plain-string one (200 text/plain)
server:Route("/api/echo", function(req)
    return {
        status = 200,
        content_type = "application/json",
        body = ('{"method":"%s","path":"%s","flag":"%s","body":"%s"}')
            :format(req.method, req.path, tostring(req.query.flag), req.body),
    }
end)
server:Route("/api/hello", function(req)
    return "hello " .. req.method
end)
server:Route("/api/post", function(req)
    return ('{"method":"%s","body":"%s"}'):format(req.method, req.body)
end)

local checks = {
    index = true,
    file = true,
    subdirectory = true,
    missing = true,
    method = true,
    head = true,
    traversal = true,
    route = true,
    keep_alive = true,
    post_body = true,
}

local function pass(name)
    assert(checks[name], "unexpected/duplicate pass: " .. name)
    checks[name] = nil
    log.info("PASS: {}", name)
    if next(checks) == nil then
        log.info("HttpServer test OK")
        shutdown()
    end
end

after(10000, function()
    local missing = {}
    for k in pairs(checks) do missing[#missing + 1] = k end
    log.error("HttpServer test FAILED, missing: {}", missing)
    os.exit(1)
end)

local http = Http { base_url = "http://127.0.0.1:" .. PORT, response_format = "text" }

-- Raw HTTP checks. Every Lua entry point runs on the event loop thread (the
-- fibers are cooperative), so a *blocking* socket call would starve the very
-- server under test — the request would sit unread until the read timed out.
-- The raw client therefore polls a non-blocking socket and sleeps (which yields
-- the fiber) while the loop serves it.
local socket = require "socket"

local function raw_connect(port)
    local sock = assert(socket.tcp())
    -- the loopback handshake completes in the kernel from the listen backlog,
    -- so this connect does not wait for the server to run
    sock:settimeout(2)
    local ok, err = sock:connect("127.0.0.1", port)
    assert(ok, "raw connect: " .. tostring(err))
    sock:settimeout(0)
    return sock
end

local function raw_send(sock, data)
    local sent = 0
    while sent < #data do
        local n, err = sock:send(data:sub(sent + 1))
        if n then sent = sent + n end
        if sent >= #data then break end
        assert(err == "timeout" or n, "raw send: " .. tostring(err))
        sleep(1)
    end
end

-- everything the peer sends until it closes the connection
local function raw_read_until_close(sock)
    local chunks = {}
    for _ = 1, 400 do
        local data, err, partial = sock:receive(4096)
        if data then
            chunks[#chunks + 1] = data
        elseif partial and #partial > 0 then
            chunks[#chunks + 1] = partial
        end
        if err == "closed" then break end
        assert(err == nil or err == "timeout", "raw read: " .. tostring(err))
        sleep(5)
    end
    return table.concat(chunks)
end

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

    local h = http:Head("/app.js"):await()
    assert(h.status == 200, "HEAD status: " .. tostring(h.status))
    assert(not h.body or h.body == "", "HEAD must carry no body: " .. tostring(h.body))
    local clen = h.headers and (h.headers["Content-Length"] or h.headers["content-length"])
    -- the length describes the entity, as for GET: only the body is omitted
    assert(tonumber(clen) == #"// fs test script",
        "HEAD carries the file's Content-Length: " .. tostring(clen))
    local htype = h.headers and (h.headers["Content-Type"] or h.headers["content-type"])
    assert(htype and tostring(htype):find("application/javascript", 1, true),
        "HEAD content type: " .. tostring(htype))
    pass("head")

    -- a path that escapes the root must be refused before anything is opened.
    -- A literal /../.. is normalized away by HTTP clients (Qt's QUrl removes
    -- dot segments before sending), so what actually reaches a server with
    -- the escape intact is the percent-encoded slash — and that must be the
    -- 403 branch, not a lookup that could reach the marker file outside root.
    local t = http:Get("/..%2F" .. marker:match("([^/\\]+)$")):await()
    assert(t.status == 403, "traversal must be rejected with 403: " .. tostring(t.status))
    assert(t.body and t.body:find("escapes the served root", 1, true),
        "traversal body: " .. tostring(t.body))
    assert(not (t.body and t.body:find("fs marker outside", 1, true)),
        "the marker file outside root must not be served")
    pass("traversal")

    local e = http:Get("/api/echo?flag=yes"):await()
    assert(e.status == 200, "route status: " .. tostring(e.status))
    local etype = e.headers and (e.headers["Content-Type"] or e.headers["content-type"])
    assert(etype and tostring(etype):find("application/json", 1, true),
        "route content type: " .. tostring(etype))
    local body = tostring(e.body)
    assert(body:find('"method":"GET"', 1, true), "route method: " .. body)
    assert(body:find('"path":"/api/echo"', 1, true), "route path: " .. body)
    assert(body:find('"flag":"yes"', 1, true), "route query: " .. body)
    local hello = http:Get("/api/hello"):await()
    assert(hello.status == 200 and tostring(hello.body):find("hello GET", 1, true),
        "string route: " .. tostring(hello.body))
    pass("route")

    -- one connection, two requests written at once: HTTP/1.1 keep-alive plus
    -- pipelining, which the parser (not a scan for "\r\n\r\n") has to frame.
    -- The second request asks for the connection to be closed, so everything
    -- arrives before the socket ends.
    local raw = raw_connect(PORT)
    raw_send(raw, "GET /app.js HTTP/1.1\r\nHost: t\r\n\r\n"
        .. "GET /index.html HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n")
    local pipelined = raw_read_until_close(raw)
    raw:close()
    assert(pipelined:find("// fs test script", 1, true),
        "keep-alive first body missing: " .. pipelined)
    assert(pipelined:find("fs test index", 1, true),
        "pipelined second body missing: " .. pipelined)
    assert(pipelined:find("Connection: keep%-alive") ~= nil,
        "keep-alive was not advertised: " .. pipelined)
    pass("keep_alive")

    -- a request body reaches the route intact
    local post_body = '{"hello":"world"}'
    local poster = raw_connect(PORT)
    raw_send(poster, "POST /api/post HTTP/1.1\r\nHost: t\r\nContent-Type: application/json\r\n"
        .. "Content-Length: " .. #post_body .. "\r\nConnection: close\r\n\r\n" .. post_body)
    local posted = raw_read_until_close(poster)
    poster:close()
    assert(posted:find('"method":"POST"', 1, true), "POST method: " .. posted)
    assert(posted:find("hello", 1, true) and posted:find("world", 1, true),
        "the request body did not reach the route: " .. posted)
    pass("post_body")
end)
