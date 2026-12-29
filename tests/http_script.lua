-- Loading the script itself over HTTP (radapter http://...): the script is
-- fetched, package.searchers gains an HTTP searcher so require() resolves
-- sibling modules, SCRIPT_PATH/SCRIPT_DIR carry the URL, and fetch/compile/
-- runtime errors are reported.

local os = require "os"

after(20000, function()
    log.error("http_script test timed out")
    os.exit(1)
end)

local EXE = app_info().executable
local PORT = 18230
local BASE = "http://127.0.0.1:" .. PORT

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function spawn(url)
    local proc = Process { program = EXE, arguments = { url }, merge_stderr = true }
    local buf, exit_code = "", nil
    pipe(proc, function(m)
        if m.stdout then buf = buf .. m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then exit_code = ev.exit_code end
    end)
    return proc, function() return buf end, function() return exit_code end
end

local http = HttpServer { port = PORT }

local function route(path, body, ctype)
    http:Route(path, function()
        return { status = 200, content_type = ctype or "text/plain", body = body }
    end)
end

route("/main.lua", [[
local mod = require("mod")
local socket = require("socket")
log.info("HTTP_MAIN|" .. tostring(SCRIPT_PATH) .. "|" .. tostring(SCRIPT_DIR)
    .. "|" .. tostring(mod.value) .. "|" .. type(socket.tcp))
local ok, err = pcall(require, "missing_mod")
log.info("HTTP_MISSING|" .. tostring(ok) .. "|" .. tostring(err))
after(100, shutdown)
]])
route("/mod.lua", 'return { value = 42 }\n')
route("/bad.lua", "this is not lua (\n")
route("/runerr.lua", 'error("http script boom")\n')
route("/badmod.lua", "local _ = require('broken_mod')\n")
route("/broken_mod.lua", "not valid lua {{{\n")

-- 1. a working script with a sibling module
do
    local _, out, code = spawn(BASE .. "/main.lua")
    wait_for("http script exit", function() return code() ~= nil end)
    local text = out()
    assert(code() == 0, "http script must exit 0: " .. text)
    local line = text:match("HTTP_MAIN|[^\n]*")
    assert(line, "expected the HTTP_MAIN line in: " .. text)
    assert(line:find("|" .. BASE .. "/main.lua|", 1, true), "SCRIPT_PATH is the URL: " .. line)
    assert(line:find("|" .. BASE .. "/|", 1, true), "SCRIPT_DIR is the base URL: " .. line)
    assert(line:find("|42|function", 1, true), "require(mod) and require(socket): " .. line)
    assert(text:find("HTTP_MISSING|false|", 1, true), "missing module reports an error: " .. text)
    assert(text:find("no http '" .. BASE .. "/missing_mod.lua'", 1, true),
        "the HTTP searcher reports the failed fetch: " .. text)
    log.info("http script + require OK")
end

-- 2. a syntax error in the fetched script
do
    local _, out, code = spawn(BASE .. "/bad.lua")
    wait_for("http bad script exit", function() return code() ~= nil end)
    assert(out():find("Error loading " .. BASE .. "/bad.lua", 1, true),
        "expected a load error: " .. out())
    log.info("http script syntax error OK")
end

-- 3. a runtime error in the fetched script
do
    local _, out, code = spawn(BASE .. "/runerr.lua")
    wait_for("http runtime error exit", function() return code() ~= nil end)
    assert(out():find("EvalHttp:", 1, true) and out():find("http script boom", 1, true),
        "expected the runtime error: " .. out())
    log.info("http script runtime error OK")
end

-- 4. a required module that fails to load
do
    local _, out, code = spawn(BASE .. "/badmod.lua")
    wait_for("http bad module exit", function() return code() ~= nil end)
    assert(out():find("broken_mod", 1, true), "expected the module error: " .. out())
    log.info("http module syntax error OK")
end

-- 5. the script URL answers 404
do
    local _, out, code = spawn(BASE .. "/no_such_script.lua")
    wait_for("http 404 exit", function() return code() ~= nil end)
    assert(out():find("Could not fetch script", 1, true), "expected a fetch error: " .. out())
    assert(out():find("404", 1, true), "expected the HTTP status: " .. out())
    log.info("http script 404 OK")
end

-- 6. the URL cannot be reached at all
do
    local _, out, code = spawn("http://127.0.0.1:1/nothing.lua")
    wait_for("http refused exit", function() return code() ~= nil end)
    assert(out():find("Could not fetch script", 1, true), "expected a fetch error: " .. out())
    log.info("http script connect error OK")
end

log.info("http_script OK")
shutdown()
