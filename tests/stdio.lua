-- Test STDIO worker roundtrip via ProcessWorker binary mode: parent spawns child
-- radapter with STDIO, sends a message through the process stdin, and verifies the
-- echoed reply arrives back on stdout (plain, lz4-compressed and modbus-CRC'd). A
-- last stage runs the child with regular files as stdin/stdout to cover the
-- uv_fs_read/uv_fs_write path.

local EXE = app_info().executable
local lfs = require "lfs"

local STAGES = {
    { label = "plain", binary = { framing = "slip", protocol = "msgpack" } },
    { label = "lz4", binary = { framing = "slip", protocol = "msgpack", compression = "lz4" } },
    { label = "crc", binary = { framing = "slip", protocol = "msgpack", crc = "modbus" } },
}

local function childScript(binary)
    local opts = {}
    for k, v in pairs(binary) do
        opts[#opts + 1] = string.format("%s=%q", k, v)
    end
    return string.format([[
    local s = STDIO{%s}
    pipe(s, function(msg)
        msg.pong = 2
        return msg
    end, s)
]], table.concat(opts, ", "))
end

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

-- A msgpack {"ping":1} frame terminated with a zero CRC: the receiver must drop it.
local BAD_CRC_FRAME = [[
import sys
sys.stdout.buffer.write(bytes([0x81, 0xa4, 0x70, 0x69, 0x6e, 0x67, 0x01, 0x00, 0x00, 0xc0]))
sys.stdout.buffer.flush()
]]

local function badCrcStage(nextStage)
    local crc_seen = false
    log.set_handler(function(msg)
        if tostring(msg.msg):find("CRC mismatch", 1, true) then
            crc_seen = true
        end
    end)
    local proc = Process {
        program = "python3",
        arguments = { "-c", BAD_CRC_FRAME },
        binary = { framing = "slip", protocol = "msgpack", crc = "modbus" },
    }
    pipe(proc, function(msg)
        error("a frame with a bad CRC must be dropped")
    end)
    after(300, function()
        log.set_handler(nil)
        assert(crc_seen, "a bad CRC frame must log a CRC mismatch")
        log.info("STDIO bad CRC test OK")
        nextStage()
    end)
end

local function pipeStage(i)
    local stage = STAGES[i]
    if not stage then
        badCrcStage(fileStage)
        return
    end
    local proc = Process {
        program = EXE,
        arguments = { "-e", childScript(stage.binary) },
        binary = stage.binary,
    }
    pipe(proc, function(msg)
        assert(msg.ping == 1, "expected ping=1")
        assert(msg.pong == 2, "expected pong=2 from child echo")
        log.info("STDIO pipe test OK ({})", stage.label)
        pipeStage(i + 1)
    end)
    pipe(proc.events, function(ev)
        if ev.started then
            proc { ping = 1 }
        end
    end)
end

pipeStage(1)

after(5000, function()
    error("STDIO test timed out")
end)
