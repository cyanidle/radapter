-- Serial worker over a pseudo-terminal: a python echo peer answers every line.
-- Self-checking: exits 0 with "serial OK", exits 1 on timeout.
--
-- Run with:
--   build/bin/radapter tests/serial.lua

local os = require "os"

local echo_py = [[
import os, pty, tty
m, s = pty.openpty()
tty.setraw(m)
tty.setraw(s)
print(os.ttyname(s), flush=True)
while True:
    try:
        data = os.read(m, 4096)
        if not data:
            break
        os.write(m, data)
    except OSError:
        break
]]

local peer = Process { program = "python3", arguments = { "-c", echo_py } }

local checks = { line_echo = true }

after(8000, function()
    local missing = {}
    for k in pairs(checks) do missing[#missing + 1] = k end
    log.error("serial FAILED, missing: {}", table.concat(missing, ", "))
    os.exit(1)
end)

local function start(port)
    local serial = Serial {
        framing = "line",
        protocol = "text",
        port = port,
        baud = 115200,
    }
    pipe(serial, function(line)
        if line == "ping" then
            checks.line_echo = nil
            log.info("PASS: line_echo")
            log.info("serial OK")
            peer:Terminate()
            shutdown()
        end
    end)
    after(200, function()
        serial "ping"
    end)
end

local out = ""
local started = false
pipe(peer, function(chunk)
    if started then return end
    out = out .. chunk.stdout
    local path = out:match("^(/dev/%S+)")
    if path then
        started = true
        start(path)
    end
end)
