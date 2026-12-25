-- Modbus RTU loopback over two bridged pseudo-terminals (python3 pty bridge).
-- Covers the SerialPort path: a request/response roundtrip in both directions.
-- Self-checking: exits 0 with "modbus RTU OK", exits 1 on timeout.
--
-- Run with:
--   build/bin/radapter tests/modbus_rtu.lua

local os = require "os"

local bridge_py = [[
import os, pty, threading, tty
m1, s1 = pty.openpty()
m2, s2 = pty.openpty()
for fd in (m1, m2, s1, s2):
    tty.setraw(fd)
def pump(src, dst):
    while True:
        try:
            data = os.read(src, 4096)
            if not data:
                break
            os.write(dst, data)
        except OSError:
            break
threading.Thread(target=pump, args=(m1, m2), daemon=True).start()
threading.Thread(target=pump, args=(m2, m1), daemon=True).start()
print(os.ttyname(s1), os.ttyname(s2), flush=True)
threading.Event().wait()
]]

local bridge = Process { program = "python3", arguments = { "-c", bridge_py } }

local checks = { slave_to_master = true, master_to_slave = true }

local function pass(name)
    assert(checks[name], "unexpected/duplicate pass: " .. name)
    checks[name] = nil
    log.info("PASS: {}", name)
    if next(checks) == nil then
        log.info("modbus RTU OK")
        bridge:Terminate()
        shutdown()
    end
end

after(8000, function()
    local missing = {}
    for k in pairs(checks) do missing[#missing + 1] = k end
    log.error("modbus RTU FAILED, missing: {}", table.concat(missing, ", "))
    os.exit(1)
end)

local function start(server_port, client_port)
    local registers = {
        holding = {
            a = { index = 0 },
            f = { index = 1, type = "float32" },
            b = { index = 3 },
        },
        coils = {
            c = { index = 0 },
        },
    }
    local slave = ModbusSlave {
        device = RtuModbusServer { port = server_port, baud = 115200 },
        slave_id = 1,
        registers = registers,
    }
    local master = ModbusMaster {
        device = RtuModbusDevice { port = client_port, baud = 115200 },
        slave_id = 1,
        poll_rate = 200,
        registers = registers,
    }

    slave { a = 7, f = 3.5, c = true }

    local seen = {}
    pipe(master, function(msg)
        for k, v in pairs(msg) do seen[k] = v end
        if seen.a == 7 and seen.f == 3.5 and seen.c == true then
            pass("slave_to_master")
        end
    end)

    after(300, function()
        master { b = 9 }
    end)

    pipe(slave, function(msg)
        if msg.b == 9 then
            pass("master_to_slave")
        end
    end)
end

local out = ""
local started = false
pipe(bridge, function(chunk)
    if started then return end
    out = out .. chunk.stdout
    local a, b = out:match("(%S+)%s+(%S+)")
    if a and b and a:match("^/dev") then
        started = true
        start(a, b)
    end
end)
