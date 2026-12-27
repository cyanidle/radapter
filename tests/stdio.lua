-- Test STDIO worker roundtrip via ProcessWorker binary mode: parent spawns child
-- radapter with STDIO, sends a message through the process stdin, and verifies the
-- echoed reply arrives back on stdout. A second stage runs the child with regular
-- files as stdin/stdout to cover the uv_fs_read/uv_fs_write path.

local EXE = app_info().executable
local lfs = require "lfs"

local CHILD = [[
    local s = STDIO{framing="slip", protocol="msgpack"}
    pipe(s, function(msg)
        msg.pong = 2
        return msg
    end, s)
]]

local function write(path, text)
    local f = assert(io.open(path, "w"))
    f:write(text)
    f:close()
end

local function fileStage()
    local dir = os.tmpname()
    os.remove(dir)
    assert(lfs.mkdir(dir), "cannot mkdir " .. dir)
    local script = dir .. "/child.lua"
    local input = dir .. "/in.txt"
    local output = dir .. "/out.txt"
    write(script, [[
        local s = STDIO{framing="line", protocol="text"}
        s "hello"
        pipe(s.events, function(ev)
            if ev.closed then
                after(200, shutdown)
            end
        end)
    ]])
    write(input, "ignored\n")

    local cmd = string.format("%q %q < %q > %q", EXE, script, input, output)
    local sh = Process { program = "/bin/sh", arguments = { "-c", cmd } }
    pipe(sh.events, function(ev)
        if ev.finished then
            local f = assert(io.open(output, "r"))
            local text = f:read("*a")
            f:close()
            assert(text == "hello\n", "expected hello in file stdout, got: " .. text)
            log.info("STDIO file test OK")
            shutdown()
        end
    end)
end

local proc = Process {
    program = EXE,
    arguments = { "-e", CHILD },
    binary = { framing = "slip", protocol = "msgpack" },
}

pipe(proc, function(msg)
    assert(msg.ping == 1, "expected ping=1")
    assert(msg.pong == 2, "expected pong=2 from child echo")
    log.info("STDIO pipe test OK")
    fileStage()
end)

pipe(proc.events, function(ev)
    if ev.started then
        proc { ping = 1 }
    end
end)

after(5000, function()
    error("STDIO test timed out")
end)
