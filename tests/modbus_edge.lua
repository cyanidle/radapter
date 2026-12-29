-- Modbus edge cases: register validation, type/packing round-trips, exception
-- and timeout paths, raw-protocol frames against the slave server, and the
-- device start failures (DNS, serial port, address in use, double claim).
-- Self-checking; exits 1 on timeout or failure.

local os = require "os"
local socket = require "socket"

after(20000, function()
    log.error("modbus_edge timed out")
    os.exit(1)
end)

local logs = {}
local function mark()
    return #logs
end
log.set_handler(function(msg)
    logs[#logs + 1] = tostring(msg.msg)
end)

local function logged(pattern, from)
    for i = (from or 1), #logs do
        if logs[i]:find(pattern, 1, true) then return true end
    end
    return false
end

local function wait_log(pattern, from, ms)
    for _ = 1, math.floor((ms or 3000) / 20) do
        if logged(pattern, from) then return true end
        sleep(20)
    end
    error("timed out waiting for log: " .. pattern)
end

local function expect_err(pattern, fn)
    local ok, err = pcall(fn)
    assert(not ok, "expected an error containing '" .. pattern .. "'")
    err = tostring(err)
    assert(err:find(pattern, 1, true), "error '" .. err .. "' lacks '" .. pattern .. "'")
end

-- raw TCP helpers for the slave-server checks
local function u16(v)
    return string.char(math.floor(v / 256) % 256, v % 256)
end

local function mbap(tx, unit, pdu)
    return u16(tx) .. u16(0) .. u16(#pdu + 1) .. string.char(unit) .. pdu
end

local function raw_connect(port)
    local s = assert(socket.tcp4())
    assert(s:connect("127.0.0.1", port))
    s:settimeout(0)
    return s
end

local function raw_send(s, data)
    local sent = 0
    while sent < #data do
        local n, err = s:send(data:sub(sent + 1))
        if n then
            sent = sent + n
        elseif err == "timeout" then
            sleep(5)
        else
            error("raw send: " .. tostring(err))
        end
    end
end

local function raw_recv(s, timeout_ms)
    local out = ""
    for _ = 1, math.max(1, math.floor((timeout_ms or 500) / 10)) do
        local data, err, partial = s:receive(4096)
        if data then out = out .. data end
        if partial then out = out .. partial end
        if data then return out end
        if err == "closed" then return out end
        sleep(10)
    end
    return out
end

-- ---------------------------------------------------------------------------
-- register validation errors
-- ---------------------------------------------------------------------------
local dummy_master_dev = TcpModbusDevice { host = "127.0.0.1", port = 1 }

expect_err("expected a modbus device, got number", function()
    return ModbusMaster { device = 42, slave_id = 1, registers = {} }
end)
expect_err("expected a modbus device, got another userdata", function()
    return ModbusSlave {
        device = dummy_master_dev, slave_id = 1, registers = {},
    }
end)
expect_err("device config expected", function() return TcpModbusDevice() end)

expect_err("cannot be writable", function()
    return ModbusSlave {
        device = TcpModbusServer { host = "127.0.0.1", port = 11800 },
        slave_id = 1,
        registers = { di = { d = { index = 0, mode = "readwrite" } } },
    }
end)
expect_err("single bit only", function()
    return ModbusSlave {
        device = TcpModbusServer { host = "127.0.0.1", port = 11800 },
        slave_id = 1,
        registers = { coils = { c = { index = 0, type = "uint16" } } },
    }
end)
expect_err("Index collision", function()
    return ModbusMaster {
        device = dummy_master_dev, slave_id = 1,
        registers = { holding = { a = { index = 0 }, b = { index = 0 } } },
    }
end)
expect_err("Register overlap", function()
    return ModbusMaster {
        device = dummy_master_dev, slave_id = 1,
        registers = { holding = { a = { index = 0, type = "float32" }, b = { index = 1 } } },
    }
end)
-- both write-only: the readable pass is empty, the write map catches the overlap
expect_err("Register overlap", function()
    return ModbusMaster {
        device = dummy_master_dev, slave_id = 1,
        registers = { holding = {
            a = { index = 0, type = "float32", mode = "write" },
            b = { index = 1, mode = "write" },
        } },
    }
end)
expect_err("would split register", function()
    return ModbusMaster {
        device = dummy_master_dev, slave_id = 1,
        registers = { holding = { f = { index = 1, type = "float32" } } },
        queries = { { type = "holding", index = 1, count = 1 } },
    }
end)

-- ---------------------------------------------------------------------------
-- register types, packings and invalid writes over a loopback
-- ---------------------------------------------------------------------------
local PORT = 11801
local regs = {
    holding = {
        u16 = { index = 0 },
        u32bb = { index = 1, type = "uint32", packing = { byte = "big", word = "big" } },
        u32ll = { index = 3, type = "uint32", packing = { byte = "little", word = "little" } },
        f32bl = { index = 5, type = "float32", packing = { byte = "big", word = "little" } },
        f32lb = { index = 7, type = "float32", packing = { byte = "little", word = "big" } },
        wo = { index = 9, mode = "write" },
        ro = { index = 10, mode = "read" },
        rof = { index = 11, type = "float32", mode = "read" },
    },
    coils = { c0 = { index = 0 }, c1 = { index = 1 } },
    input = { in1 = { index = 0 } },
    di = { d1 = { index = 0 } },
}

local slave_dev = TcpModbusServer { host = "127.0.0.1", port = PORT }
local slave = ModbusSlave { device = slave_dev, slave_id = 1, registers = regs }
local master = ModbusMaster {
    device = TcpModbusDevice { host = "127.0.0.1", port = PORT },
    slave_id = 1, poll_rate = 200, response_time = 500, write_retries = 0, registers = regs,
}

slave {
    u16 = 7, u32bb = 4000000000, u32ll = 123456789, f32bl = 6.25, f32lb = -90.5,
    ro = 9, rof = 2.5, in1 = 11, d1 = true, c0 = true, c1 = false,
}

local seen = {}
local connected = false
pipe(master.events, function(ev)
    if ev.state == "ConnectedState" then connected = true end
end)
pipe(master, function(msg)
    for k, v in pairs(msg) do seen[k] = v end
end)

for _ = 1, 100 do
    if connected and seen.u16 == 7 and seen.f32lb == -90.5 and seen.rof == 2.5
        and seen.c0 == true and seen.c1 == false and seen.d1 == true and seen.in1 == 11 then
        break
    end
    sleep(20)
end
assert(connected, "master never connected")
assert(seen.u16 == 7, "u16: " .. tostring(seen.u16))
assert(seen.u32bb == 4000000000, "u32 big/big: " .. tostring(seen.u32bb))
assert(seen.u32ll == 123456789, "u32 little/little: " .. tostring(seen.u32ll))
assert(seen.f32bl == 6.25, "f32 big/little: " .. tostring(seen.f32bl))
assert(seen.f32lb == -90.5, "f32 little/big: " .. tostring(seen.f32lb))
assert(seen.ro == 9 and seen.in1 == 11 and seen.d1 == true and seen.c0 == true and seen.c1 == false,
    "other banks: " .. json_encode(seen))

-- writes in every packing round-trip through the slave
local slave_seen = {}
pipe(slave, function(msg)
    for k, v in pairs(msg) do slave_seen[k] = v end
end)
master { u32bb = 3999999999, u32ll = 4000000000, f32bl = -1.5, f32lb = 123.25, wo = 55, c0 = 0 }
for _ = 1, 100 do
    if slave_seen.u32bb == 3999999999 and slave_seen.u32ll == 4000000000
        and slave_seen.f32bl == -1.5 and slave_seen.f32lb == 123.25 and slave_seen.wo == 55
        and slave_seen.c0 == false then
        break
    end
    sleep(20)
end
assert(slave_seen.u32bb == 3999999999 and slave_seen.u32ll == 4000000000,
    "u32 write round-trip: " .. json_encode(slave_seen))
assert(slave_seen.f32bl == -1.5 and slave_seen.f32lb == 123.25,
    "f32 write round-trip: " .. json_encode(slave_seen))
assert(slave_seen.wo == 55 and slave_seen.c0 == false, "wo/coil write: " .. json_encode(slave_seen))
-- a write-only register echoes its value back from the master
local wo_echo = match_msg(master, function(m) return m.wo == 66 end)
master { wo = 66 }
assert(wo_echo:await(1000), "write-only echo")

-- invalid values are rejected with a readable message and leave the slave alone
local bad_mark = mark()
master { u16 = -5, u32bb = 1.5, f32bl = "text", c0 = "not a bool" }
wait_log("could not encode 'u16' <= -5", bad_mark)
wait_log("could not encode 'u32bb' <= 1.5", bad_mark)
wait_log("could not encode 'f32bl' <= 'text'", bad_mark)
wait_log("could not encode 'c0' <= 'not a bool'", bad_mark)
sleep(100)
master { u16 = 123456 }
wait_log("could not encode 'u16' <= 123456", bad_mark)
master { u16 = bytes("x") }
wait_log("could not encode 'u16' <= bytes", bad_mark)
master { u32bb = 4294967296 }
wait_log("could not encode 'u32bb' <= 4294967296", bad_mark)

-- ---------------------------------------------------------------------------
-- master exceptions: reads and writes outside the slave's defined bank
-- ---------------------------------------------------------------------------
local edge_port = 11802
local edge_slave = ModbusSlave {
    device = TcpModbusServer { host = "127.0.0.1", port = edge_port },
    slave_id = 1,
    registers = { holding = { a = { index = 0 } } },
}
local edge_master = ModbusMaster {
    device = TcpModbusDevice { host = "127.0.0.1", port = edge_port },
    slave_id = 1, poll_rate = 200, response_time = 500, write_retries = 2,
    registers = { holding = { a = { index = 0 }, far = { index = 50 } } },
}
local em_mark = mark()
wait_log("Modbus exception", em_mark, 3000)
assert(logged("error in slave_id(1), registers(50-50)", em_mark),
    "exception describes the request: " .. table.concat(logs, " | "):sub(1, 400))

-- manual queries across the other register banks
local mq_port = 11803
local mq_slave = ModbusSlave {
    device = TcpModbusServer { host = "127.0.0.1", port = mq_port },
    slave_id = 1,
    registers = {
        holding = { h0 = { index = 0 }, h1 = { index = 1 } },
        coils = { c0 = { index = 0 }, c1 = { index = 1 } },
        di = { d0 = { index = 0 } },
        input = { i0 = { index = 0 } },
    },
}
local mq_master = ModbusMaster {
    device = TcpModbusDevice { host = "127.0.0.1", port = mq_port },
    slave_id = 1, poll_rate = 200, response_time = 500,
    registers = {
        holding = { h0 = { index = 0 }, h1 = { index = 1 } },
        coils = { c0 = { index = 0 }, c1 = { index = 1 } },
        di = { d0 = { index = 0 } },
        input = { i0 = { index = 0 } },
    },
    queries = {
        { type = "holding", index = 0, count = 2 },
        { type = "coil", index = 0, count = 2 },
        { type = "di", index = 0, count = 1 },
        { type = "input", index = 0, count = 1 },
    },
}
mq_slave { h0 = 3, h1 = 4, c0 = true, c1 = false, d0 = true, i0 = 5 }
local mq = {}
pipe(mq_master, function(msg)
    for k, v in pairs(msg) do mq[k] = v end
end)
for _ = 1, 100 do
    if mq.h0 == 3 and mq.h1 == 4 and mq.c1 == false and mq.d0 == true and mq.i0 == 5 then break end
    sleep(20)
end
assert(mq.h0 == 3 and mq.h1 == 4 and mq.c0 == true and mq.c1 == false and mq.d0 == true and mq.i0 == 5,
    "manual queries: " .. json_encode(mq))

-- ---------------------------------------------------------------------------
-- raw protocol frames against the slave server
-- ---------------------------------------------------------------------------
local raw_port = 11804
local raw_slave = ModbusSlave {
    device = TcpModbusServer { host = "127.0.0.1", port = raw_port },
    slave_id = 1,
    registers = {
        holding = { h = { index = 0 }, h2 = { index = 1 } },
        coils = { c = { index = 0 }, c2 = { index = 1 } },
        di = { d = { index = 0 } },
    },
}
raw_slave { h = 258, h2 = 512, c = true, c2 = false, d = true }
sleep(150)

-- read holding (function 3): byte count + big-endian words
do
    local s = raw_connect(raw_port)
    raw_send(s, mbap(7, 1, string.char(3) .. u16(0) .. u16(2)))
    local r = raw_recv(s, 300)
    assert(#r == 13, "read holding reply length: " .. #r)
    assert(r:byte(8) == 3 and r:byte(9) == 4, "read holding pdu")
    assert(r:byte(10) * 256 + r:byte(11) == 258, "read holding value 0")
    assert(r:byte(12) * 256 + r:byte(13) == 512, "read holding value 1")
    s:close()
end

-- read coils (function 1) and discrete inputs (function 2)
do
    local s = raw_connect(raw_port)
    raw_send(s, mbap(8, 1, string.char(1) .. u16(0) .. u16(2)))
    local r = raw_recv(s, 300)
    assert(#r == 10 and r:byte(8) == 1 and r:byte(9) == 1 and r:byte(10) == 1,
        "read coils reply: " .. json_encode(r))
    raw_send(s, mbap(9, 1, string.char(2) .. u16(0) .. u16(1)))
    r = raw_recv(s, 300)
    assert(#r == 10 and r:byte(8) == 2 and r:byte(10) == 1, "read di reply")
    s:close()
end

-- illegal address read returns an exception response
do
    local s = raw_connect(raw_port)
    raw_send(s, mbap(10, 1, string.char(3) .. u16(100) .. u16(1)))
    local r = raw_recv(s, 300)
    assert(#r == 9 and r:byte(8) == 0x83 and r:byte(9) == 2,
        "illegal address exception: " .. json_encode(r))
    s:close()
end

-- unsupported function code returns an illegal-function exception (or nothing)
do
    local s = raw_connect(raw_port)
    raw_send(s, mbap(11, 1, string.char(0x2B) .. u16(0) .. u16(1)))
    local r = raw_recv(s, 300)
    if #r > 0 then
        assert(r:byte(8) == 0xAB or r:byte(8) == 0x2B, "unknown function reply: " .. json_encode(r))
    end
    s:close()
end

-- a foreign unit id and a broadcast (unit 0) frame
do
    local s = raw_connect(raw_port)
    raw_send(s, mbap(12, 5, string.char(3) .. u16(0) .. u16(1)))
    local r = raw_recv(s, 200)
    assert(r == "", "foreign unit id must be ignored")
    local got = match_msg(raw_slave, function(m) return m.c == false end)
    raw_send(s, mbap(13, 0, string.char(5) .. u16(0) .. u16(0x0000)))
    local rb = raw_recv(s, 150)
    if #rb > 0 then
        log.info("broadcast reply: {}", json_encode(rb))
    end
    assert(rb == "" or (#rb == 12 and rb:byte(8) == 5), "broadcast reply: " .. json_encode(rb))
    assert(got:await(1000), "broadcast write applied")
    s:close()
end

-- write multiple coils (15) and multiple registers (16) update the slave
do
    local seen15 = match_msg(raw_slave, function(m) return m.c == true and m.c2 == true end)
    local s = raw_connect(raw_port)
    raw_send(s, mbap(14, 1, string.char(15) .. u16(0) .. u16(2) .. string.char(1) .. string.char(3)))
    local r = raw_recv(s, 300)
    assert(#r == 12 and r:byte(8) == 15, "write coils reply: " .. json_encode(r))
    assert(seen15:await(1000), "write multiple coils applied")
    s:close()
end
do
    local seen16 = match_msg(raw_slave, function(m) return m.h == 17 and m.h2 == 18 end)
    local s = raw_connect(raw_port)
    raw_send(s, mbap(15, 1, string.char(16) .. u16(0) .. u16(2) .. string.char(4) .. u16(17) .. u16(18)))
    local r = raw_recv(s, 300)
    assert(#r == 12 and r:byte(8) == 16, "write registers reply: " .. json_encode(r))
    assert(seen16:await(1000), "write multiple registers applied")
    s:close()
end

-- short frame + close, and an invalid MBAP length drop the connection cleanly
do
    local s = raw_connect(raw_port)
    raw_send(s, string.char(1, 2, 3))
    s:close()
    sleep(50)
    local s2 = raw_connect(raw_port)
    raw_send(s2, u16(20) .. u16(0) .. u16(1) .. string.char(1))
    local r = raw_recv(s2, 200)
    assert(r == "", "bad MBAP length gets no reply")
    s2:close()
    sleep(50)
    -- the server is still alive for a valid request
    local s3 = raw_connect(raw_port)
    raw_send(s3, mbap(21, 1, string.char(3) .. u16(0) .. u16(1)))
    local r3 = raw_recv(s3, 300)
    assert(#r3 == 11 and r3:byte(8) == 3 and r3:byte(10) * 256 + r3:byte(11) == 17,
        "slave still serves after bad frames")
    s3:close()
end

-- ---------------------------------------------------------------------------
-- device start failures and ownership
-- ---------------------------------------------------------------------------
-- a server device cannot be claimed twice
do
    local dev = TcpModbusServer { host = "127.0.0.1", port = 11805 }
    local first = ModbusSlave { device = dev, slave_id = 1, registers = { holding = { a = { index = 0 } } } }
    expect_err("already claimed by", function()
        return ModbusSlave { device = dev, slave_id = 2, registers = { holding = { a = { index = 0 } } } }
    end)
    first:destroy()
end

-- address in use: the second server reports the bind failure and binds once the
-- port is free again
do
    local p = 11806
    local s1 = ModbusSlave {
        device = TcpModbusServer { host = "127.0.0.1", port = p },
        slave_id = 1, registers = { holding = { a = { index = 0 } } },
    }
    wait_log("listening")
    local bm = mark()
    local s2 = ModbusSlave {
        device = TcpModbusServer { host = "127.0.0.1", port = p, reconnect_timeout_ms = 100 },
        slave_id = 1, registers = { holding = { a = { index = 0 } } },
    }
    wait_log("could not start", bm, 2000)
    s1:destroy()
    wait_log("listening", bm, 3000)
    s2:destroy()
end

-- DNS lookup failure for a master device and for a named server bind
do
    local dm = mark()
    local bad_dns = ModbusMaster {
        device = TcpModbusDevice { host = "no-such-host.invalid", port = 11807, reconnect_timeout_ms = 5000 },
        slave_id = 1, poll_rate = 100, registers = { holding = { a = { index = 0 } } },
    }
    wait_log("connection failed", dm, 3000)
    bad_dns:destroy()

    local sm = mark()
    local bad_bind = ModbusSlave {
        device = TcpModbusServer { host = "no-such-host.invalid", port = 11807, reconnect_timeout_ms = 5000 },
        slave_id = 1, registers = { holding = { a = { index = 0 } } },
    }
    wait_log("could not start", sm, 3000)
    bad_bind:destroy()
end

-- a serial device whose port does not exist fails to open and retries
do
    local sm = mark()
    local rtu_slave = ModbusSlave {
        device = RtuModbusServer { port = "/dev/radapter-no-such-port-xyz", reconnect_timeout_ms = 100 },
        slave_id = 1, registers = { holding = { a = { index = 0 } } },
    }
    wait_log("could not start", sm, 2000)
    rtu_slave:destroy()

    local dm = mark()
    local rtu_master = ModbusMaster {
        device = RtuModbusDevice { port = "/dev/radapter-no-such-port-xyz", reconnect_timeout_ms = 100 },
        slave_id = 1, poll_rate = 100, registers = { holding = { a = { index = 0 } } },
    }
    wait_log("could not open", dm, 2000)
    rtu_master:destroy()
end

-- IPv6 loopback binding, when the host has IPv6
do
    local p = 11808
    local sm = mark()
    local v6_slave = ModbusSlave {
        device = TcpModbusServer { host = "::1", port = p },
        slave_id = 1, registers = { holding = { a = { index = 0 } } },
    }
    local listening = false
    for _ = 1, 50 do
        if logged("listening", sm) then listening = true break end
        sleep(20)
    end
    if listening then
        local v6_master = ModbusMaster {
            device = TcpModbusDevice { host = "::1", port = p },
            slave_id = 1, poll_rate = 200, registers = { holding = { a = { index = 0 } } },
        }
        v6_slave { a = 44 }
        local got = match_msg(v6_master, function(m) return m.a == 44 end):await(2000)
        assert(got, "ipv6 loopback read")
        v6_master:destroy()
    else
        log.info("ipv6 ::1 not available, skipping that check")
    end
    v6_slave:destroy()
end

log.set_handler(nil)
log.info("modbus_edge OK")
shutdown()
