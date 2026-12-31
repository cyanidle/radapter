-- Modbus register types, function codes, validators, write-only echo, manual
-- queries and reconnect, all over a local TCP loopback.
-- Self-checking: exits 0 on success, 1 on timeout.
--
-- Run with:
--   build/bin/radapter tests/modbus_registers.lua

local PORT = 11602
local PORT2 = 11603

local checks = {
    read_all = true, write_float = true, write_coils = true, write_only = true,
    validator = true, manual = true, reconnect = true, events = true,
}
local function pass(name)
    if not checks[name] then return end
    checks[name] = nil
    log.info("PASS: {}", name)
    if next(checks) == nil then
        log.info("modbus registers OK")
        shutdown()
    end
end

after(8000, function()
    local missing = {}
    for k in pairs(checks) do missing[#missing + 1] = k end
    log.error("FAIL, missing: {}", table.concat(missing, ", "))
    os.exit(1)
end)

local allow_validator = false
local registers = {
    holding = {
        f = { index = 0, type = "float32" },
        a = { index = 2 },
        b = { index = 3 },
        wo = { index = 4, mode = "w" },
        ro = { index = 5, mode = "r" },
        val = { index = 6, validator = function() return allow_validator end },
    },
    input = {
        inp = { index = 10 },
        inpf = { index = 11, type = "float32" },
    },
    coils = {
        c0 = { index = 0 },
        c1 = { index = 1 },
        c2 = { index = 2 },
    },
    di = {
        d0 = { index = 0 },
    },
}

local slave = ModbusSlave {
    device = TcpModbusServer { host = "0.0.0.0", port = PORT },
    slave_id = 1,
    registers = registers,
}

local master = ModbusMaster {
    device = TcpModbusDevice { host = "localhost", port = PORT },
    slave_id = 1,
    poll_rate = 200,
    registers = registers,
}

pipe(master.events, function(ev)
    if ev.state == "ConnectedState" then
        pass("events")
    end
end)

local slave_seen = {}
pipe(slave, function(msg)
    for k, v in pairs(msg) do slave_seen[k] = v end
    if slave_seen.f == -12.25 and slave_seen.a == 100 and slave_seen.b == 200 then
        pass("write_float")
    end
    if slave_seen.c1 == true and slave_seen.c2 == false then
        pass("write_coils")
    end
    if slave_seen.val == 6 then
        pass("validator")
    end
end)

local master_seen = {}
pipe(master, function(msg)
    for k, v in pairs(msg) do master_seen[k] = v end
    if master_seen.inp == 42 and master_seen.inpf == 7.5
        and master_seen.c0 == true and master_seen.c1 == false and master_seen.c2 == true
        and master_seen.d0 == true and master_seen.ro == 9 then
        pass("read_all")
    end
    if master_seen.wo == 55 then
        pass("write_only")
    end
end)

local manual = ModbusMaster {
    device = TcpModbusDevice { host = "127.0.0.1", port = PORT },
    slave_id = 1,
    poll_rate = 200,
    registers = { holding = { a = { index = 2 }, b = { index = 3 } } },
    queries = { { type = "holding", index = 2, count = 2 } },
}
local manual_seen = {}
pipe(manual, function(msg)
    for k, v in pairs(msg) do manual_seen[k] = v end
    if manual_seen.a == 100 and manual_seen.b == 200 then
        pass("manual")
    end
end)

slave { inp = 42, inpf = 7.5, c0 = true, c1 = false, c2 = true, d0 = true, ro = 9 }

after(600, function()
    master { f = -12.25, a = 100, b = 200, wo = 55 }
    master { c1 = true, c2 = false }
    master { val = 5 }
end)

after(900, function()
    allow_validator = true
    master { val = 6 }
end)

-- master created before the server: it reconnects once the server appears
local master2 = ModbusMaster {
    device = TcpModbusDevice { host = "127.0.0.1", port = PORT2, reconnect_timeout_ms = 100 },
    slave_id = 1,
    poll_rate = 200,
    registers = { holding = { x = { index = 0 } } },
}
pipe(master2, function(msg)
    if msg.x == 77 then
        pass("reconnect")
    end
end)
after(400, function()
    local late = ModbusSlave {
        device = TcpModbusServer { host = "0.0.0.0", port = PORT2 },
        slave_id = 1,
        registers = { holding = { x = { index = 0 } } },
    }
    late { x = 77 }
end)
