-- Http worker edge cases: every verb, body encodings, response formats, query
-- and header encoding (UTF-8), redirects, per-request options, TLS config
-- defaults, the message-send form and argument validation.

local os = require "os"

after(20000, function()
    log.error("http_edge test timed out")
    os.exit(1)
end)

local PORT = 18250
local BASE = "http://127.0.0.1:" .. PORT

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 5000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function expect_error(fn, what)
    local ok, err = pcall(fn)
    assert(not ok, "'" .. what .. "' must raise")
    assert(tostring(err):find(what, 1, true), "unexpected error: " .. tostring(err))
end

local last_echo = nil
local server = HttpServer { port = PORT }
server:Route("/echo", function(req)
    last_echo = req
    return json_encode {
        method = req.method, url = req.url, path = req.path,
        query = req.query, headers = req.headers, body = req.body,
    }
end)
server:Route("/redir", function()
    return { status = 302, headers = { Location = "/target" }, body = "" }
end)
server:Route("/target", function() return "landed" end)
server:Route("/bin", function()
    return { status = 200, content_type = "application/octet-stream", body = bytes("\0\255\254") }
end)
server:Route("/emoji", function()
    return { status = 200, content_type = "text/plain; charset=utf-8", body = "ok 😀" }
end)
server:Route("/empty", function() return { status = 200, body = "" } end)

local http = Http { base_url = BASE, response_format = "json" }

local function header(headers, name)
    for k, v in pairs(headers or {}) do
        if tostring(k):lower() == name:lower() then return v end
    end
    return nil
end

-- 1. the whole verb matrix reaches the server with the right method
do
    local verbs = {
        { "GET", function() return http:Get("/echo") end },
        { "POST", function() return http:Post("/echo", { a = 1 }) end },
        { "PUT", function() return http:Put("/echo", "text body") end },
        { "PATCH", function() return http:Patch("/echo", bytes("raw")) end },
        { "DELETE", function() return http:Delete("/echo") end },
        { "OPTIONS", function() return http:Options("/echo") end },
    }
    for _, v in ipairs(verbs) do
        local r = v[2]():await()
        assert(r.status == 200, v[1] .. " status: " .. tostring(r.status))
        assert(r.body.method == v[1], v[1] .. " method: " .. tostring(r.body.method))
    end
    local head = http:Head("/echo"):await()
    assert(head.status == 200, "HEAD status: " .. tostring(head.status))
    assert(head.body == nil, "HEAD body must be empty: " .. tostring(head.body))
    log.info("http verbs OK")
end

-- 2. body encodings and per-request response formats
do
    local r = http:Post("/echo", { a = 1 }):await()
    assert(r.body.body:find('"a":1', 1, true), "table body is json: " .. tostring(r.body.body))
    assert(header(r.body.headers, "content-type") == "application/json",
        "json content type: " .. tostring(header(r.body.headers, "content-type")))

    local s = http:Post("/echo", "plain text"):await()
    assert(s.body.body == "plain text", "string body: " .. tostring(s.body.body))

    local b = http:Post("/echo", bytes("bin-body")):await()
    assert(b.body.body == "bin-body", "bytes body: " .. tostring(b.body.body))

    local n = http:Post("/echo", 123):await()
    assert(n.body.body == "123", "number body stringified: " .. tostring(n.body.body))

    local text = http:Get("/echo", { format = "text" }):await()
    assert(type(text.body) == "string" and text.body:find('"method":"GET"', 1, true),
        "text format: " .. tostring(text.body))

    local raw = http:Get("/bin", { format = "raw" }):await()
    assert(raw.body == bytes("\0\255\254"), "raw format is bytes")

    local bin_text = http:Get("/bin", { format = "text" }):await()
    assert(bin_text.body == bytes("\0\255\254"), "non-utf8 text format falls back to bytes")

    local emoji = http:Get("/emoji", { format = "text" }):await()
    assert(emoji.body == "ok 😀", "utf8 text: " .. tostring(emoji.body))

    local empty = http:Get("/empty"):await()
    assert(empty.body == nil, "an empty json body is nil: " .. tostring(empty.body))
    log.info("http bodies/formats OK")
end

-- 3. absolute urls, base_url resolution and relative paths
do
    local abs = http:Get(BASE .. "/target", { format = "text" }):await()
    assert(abs.status == 200 and abs.body == "landed", "absolute url")
    local rel_base = Http { base_url = BASE .. "/", response_format = "text" }
    local rel = rel_base:Get("target"):await()
    assert(rel.status == 200 and rel.body == "landed", "relative to base: " .. tostring(rel.body))
    local root = rel_base:Get(""):await()
    assert(root.status == 404, "an empty url requests the base root: " .. tostring(root.status))
    log.info("http url resolution OK")
end

-- 4. unicode query values are percent-encoded and decoded by the server
do
    local r = http:Get("/echo", {
        query = { a = "x y", e = "привет", emo = "😀" },
        headers = { ["X-Test"] = "1" },
        timeout_ms = 5000,
    }):await()
    assert(r.status == 200, "unicode query status: " .. tostring(r.status))
    assert(r.body.query.a == "x y", "space query value: " .. tostring(r.body.query.a))
    assert(r.body.query.e == "привет", "cyrillic query value: " .. tostring(r.body.query.e))
    assert(r.body.query.emo == "😀", "emoji query value: " .. tostring(r.body.query.emo))
    assert(header(r.body.headers, "x-test") == "1",
        "custom request header must arrive: " .. json_encode(r.body.headers))
    log.info("http query encoding OK")
end

-- 5. redirects: followed by default, left alone with follow_redirects=false
do
    local followed = http:Get("/redir", { format = "text" }):await()
    assert(followed.status == 200 and followed.body == "landed",
        "redirect must be followed: " .. tostring(followed.body))
    local nofollow = Http { base_url = BASE, response_format = "text", follow_redirects = false }
    local raw = nofollow:Get("/redir"):await()
    assert(raw.status == 302, "redirect must not be followed: " .. tostring(raw.status))
    log.info("http redirects OK")
end

-- 6. TLS file options are harmless on plain http, and message send posts the body
do
    local tls = Http {
        base_url = BASE, response_format = "text",
        cert_file = "/no-such-cert.pem", key_file = "/no-such-key.pem",
    }
    local r = tls:Get("/target"):await()
    assert(r.status == 200 and r.body == "landed", "plain http with tls config")

    local poster = Http { base_url = BASE .. "/echo", response_format = "json" }
    last_echo = nil
    poster { greeting = "hi" }
    wait_for("posted request", function() return last_echo ~= nil end)
    assert(last_echo.method == "POST", "OnMsg posts: " .. tostring(last_echo.method))
    assert(tostring(last_echo.body):find('"greeting":"hi"', 1, true),
        "OnMsg body: " .. tostring(last_echo.body))

    local logged = {}
    log.set_handler(function(m) logged[#logged + 1] = tostring(m.msg) end)
    local bad = Http { base_url = "http://127.0.0.1:1" }
    bad { x = 1 }
    wait_for("failed post logged", function()
        for _, l in ipairs(logged) do
            if l:find("request failed", 1, true) then return true end
        end
        return false
    end)
    log.set_handler(nil)
    log.info("http tls/post OK")
end

-- 7. argument validation
do
    expect_error(function() http:Get() end, "Http GET: url expected")
    expect_error(function() http:Post() end, "Http POST: url expected")
    expect_error(function() http:Get("/echo", {}, 42) end, "callback must be a function")
    expect_error(function() http:Get("/echo", { format = "bogus" }) end, "Invalid value for enum")
end

log.info("http_edge OK")
shutdown()
