-- HttpServer edge cases: status reason phrases, route response forms (extra
-- headers, bytes bodies, nil), failing route handlers, query decoration,
-- static unknown extensions, and the header/body limit and malformed-request
-- responses.

local os = require "os"
local lfs = require "lfs"
local socket = require "socket"

after(15000, function()
    log.error("httpserver_edge test timed out")
    os.exit(1)
end)

local PORT = 18240
local PORT2 = 18241

local root = os.tmpname()
os.remove(root)
assert(lfs.mkdir(root), "cannot mkdir " .. root)
do
    local f = assert(io.open(root .. "/data.xyz", "w"))
    f:write("unknown type")
    f:close()
end

local logged = {}
log.set_handler(function(m)
    logged[#logged + 1] = tostring(m.msg)
end)

local server = HttpServer { port = PORT }
server:Route("/s/", function(req)
    local code = tonumber(req.path:sub(4)) or 500
    return { status = code, body = "" }
end)
server:Route("/headers", function()
    return { status = 200, headers = { ["X-Test"] = "abc", ["X-Other"] = "z" }, body = "hdr" }
end)
server:Route("/bytes", function()
    return { status = 200, content_type = "application/octet-stream", body = bytes("bin\0data") }
end)
server:Route("/bytesraw", function()
    return bytes("raw\0bytes")
end)
server:Route("/boom", function()
    error("handler boom")
end)
server:Route("/nil", function()
    return nil
end)
server:Route("/query", function(req)
    return json_encode { flag = req.query.flag, other = req.query.other }
end)

local server2 = HttpServer { port = PORT2, root = root, max_body_kb = 1, max_header_kb = 1 }

local function raw_request(port, data)
    local sock = assert(socket.tcp())
    sock:settimeout(2)
    assert(sock:connect("127.0.0.1", port))
    sock:settimeout(0)
    local sent = 0
    while sent < #data do
        local n, err = sock:send(data:sub(sent + 1))
        if n then sent = sent + n end
        if sent >= #data then break end
        assert(err == "timeout" or n, "raw send: " .. tostring(err))
        sleep(1)
    end
    local chunks = {}
    for _ = 1, 2000 do
        local chunk, err, partial = sock:receive(4096)
        if chunk then
            chunks[#chunks + 1] = chunk
        elseif partial and #partial > 0 then
            chunks[#chunks + 1] = partial
        end
        if err == "closed" then break end
        assert(err == nil or err == "timeout", "raw read: " .. tostring(err))
        sleep(1)
    end
    sock:close()
    return table.concat(chunks)
end

local function ends_with(s, suffix)
    return s:sub(-#suffix) == suffix
end

local function get(port, path, method)
    return raw_request(port, (method or "GET") .. " " .. path
        .. " HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n")
end

-- 1. every status reason phrase
for _, c in ipairs {
    { 204, "No Content" }, { 301, "Moved Permanently" }, { 302, "Found" },
    { 304, "Not Modified" }, { 400, "Bad Request" }, { 401, "Unauthorized" },
    { 413, "Payload Too Large" }, { 431, "Request Header Fields Too Large" },
    { 500, "Internal Server Error" }, { 501, "Not Implemented" }, { 599, "Unknown" },
} do
    local resp = get(PORT, "/s/" .. c[1])
    local code, reason = resp:match("^HTTP/1%.1 (%d+) ([^\r\n]+)")
    assert(tonumber(code) == c[1] and reason == c[2],
        "status " .. c[1] .. ": got " .. tostring(resp:match("^[^\r\n]+")))
end
log.info("status reasons OK")

-- 2. extra response headers, bytes bodies, nil and HEAD
do
    local resp = get(PORT, "/headers")
    assert(resp:find("X-Test: abc\r\n", 1, true), "extra header missing: " .. resp)
    assert(resp:find("X-Other: z\r\n", 1, true), "extra header missing: " .. resp)
    assert(resp:find("Content-Length: 3\r\n", 1, true), "body length: " .. resp)
    assert(ends_with(resp, "hdr"), "body: " .. resp)

    local head = get(PORT, "/headers", "HEAD")
    assert(head:find("Content-Length: 3\r\n", 1, true), "HEAD length: " .. head)
    assert(ends_with(head, "\r\n\r\n"), "HEAD must have no body: " .. head)

    local b = get(PORT, "/bytes")
    assert(b:find("Content-Type: application/octet-stream\r\n", 1, true), b)
    assert(b:find("bin\0data", 1, true), "bytes body missing: " .. b)

    local br = get(PORT, "/bytesraw")
    assert(br:find("raw\0bytes", 1, true), "bytes string route missing: " .. br)

    local nilr = get(PORT, "/nil")
    local code = nilr:match("^HTTP/1%.1 (%d+)")
    assert(code == "200", "nil route status: " .. nilr)
    assert(nilr:find("Content-Length: 0\r\n", 1, true), "nil route body: " .. nilr)
    log.info("route responses OK")
end

-- 3. a failing route answers 500 and logs the error
do
    local resp = get(PORT, "/boom")
    assert(resp:match("^HTTP/1%.1 500 "), "booming route status: " .. resp)
    assert(resp:find("handler boom", 1, true), "booming route body: " .. resp)
    local found = false
    for _, l in ipairs(logged) do
        if l:find("route /boom failed", 1, true) and l:find("handler boom", 1, true) then
            found = true
        end
    end
    assert(found, "the route failure must be logged")
    log.info("route error OK")
end

-- 4. query parsing: '+' is a space, percent escapes decode, empty parts are skipped
do
    local resp = get(PORT, "/query?&&flag=a+b%20c&other=%41")
    assert(ends_with(resp, '{"flag":"a b c","other":"A"}'), "query decode: " .. resp)
    log.info("query decode OK")
end

-- 5. static file with an unknown extension is application/octet-stream
do
    local r = get(PORT2, "/data.xyz")
    assert(r:match("^HTTP/1%.1 200 "), "static status: " .. r)
    assert(r:find("Content-Type: application/octet-stream\r\n", 1, true), r)
    assert(ends_with(r, "unknown type"), r)
end

-- 6. limits and malformed requests
do
    local big = string.rep("a", 2048)
    local body = raw_request(PORT2,
        "POST / HTTP/1.1\r\nHost: t\r\nContent-Length: " .. #big .. "\r\n"
        .. "Connection: close\r\n\r\n" .. big)
    assert(body:match("^HTTP/1%.1 413 "), "oversize body: " .. body)
    assert(ends_with(body, "request body too large\n"), body)

    local hdr = raw_request(PORT2,
        "GET / HTTP/1.1\r\nHost: t\r\nX-Big: " .. big .. "\r\nConnection: close\r\n\r\n")
    assert(hdr:match("^HTTP/1%.1 431 "), "oversize header: " .. hdr)
    assert(ends_with(hdr, "request header fields too large\n"), hdr)

    local bad = raw_request(PORT2, "NOT A REQUEST\r\n\r\n")
    assert(bad:match("^HTTP/1%.1 400 "), "malformed request: " .. bad)
    assert(ends_with(bad, "malformed request\n"), bad)
    log.info("limits and malformed requests OK")
end

log.set_handler(nil)
log.info("httpserver_edge OK")
shutdown()
