-- Register packing verified against pymodbus: the wire registers our slave
-- serves must equal what pymodbus encodes for the same value/word order
-- (byte="little" swaps the two bytes of each register, pymodbus has no knob for
-- that), and registers pymodbus encodes and writes must decode back to the same
-- value in our slave and master. Skipped when python3 cannot import pymodbus.

local os = require "os"

after(15000, function()
    log.error("modbus_pymodbus test timed out")
    os.exit(1)
end)

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local probe = Process { program = "python3", arguments = { "-c", "import pymodbus" } }
local probe_ok = nil
pipe(probe.events, function(ev)
    if ev.finished then probe_ok = ev.exit_code == 0 end
end)
wait_for("pymodbus probe", function() return probe_ok ~= nil end, 5000)

if not probe_ok then
    log.info("modbus_pymodbus SKIPPED (python3 cannot import pymodbus)")
    shutdown()
    return
end

local PORT = 11960
local U32_INIT, U32_NEW = 0x12345678, 0xDEADBEEF
local F32_INIT, F32_NEW = -90.5, 123.25

local function packing(byte, word)
    return { byte = byte, word = word }
end
local regs = {
    holding = {
        u_bb = { index = 0, type = "uint32", packing = packing("big", "big") },
        u_bl = { index = 2, type = "uint32", packing = packing("big", "little") },
        u_lb = { index = 4, type = "uint32", packing = packing("little", "big") },
        u_ll = { index = 6, type = "uint32", packing = packing("little", "little") },
        f_bb = { index = 8, type = "float32", packing = packing("big", "big") },
        f_bl = { index = 10, type = "float32", packing = packing("big", "little") },
        f_lb = { index = 12, type = "float32", packing = packing("little", "big") },
        f_ll = { index = 14, type = "float32", packing = packing("little", "little") },
        u_def = { index = 16, type = "uint32" },
        f_def = { index = 18, type = "float32" },
    },
}

local slave_dev = TcpModbusServer { host = "127.0.0.1", port = PORT }
local slave = ModbusSlave { device = slave_dev, slave_id = 1, registers = regs }
local master = ModbusMaster {
    device = TcpModbusDevice { host = "127.0.0.1", port = PORT },
    slave_id = 1, poll_rate = 100, response_time = 500, write_retries = 0,
    registers = regs,
}

slave {
    u_bb = U32_INIT, u_bl = U32_INIT, u_lb = U32_INIT, u_ll = U32_INIT,
    f_bb = F32_INIT, f_bl = F32_INIT, f_lb = F32_INIT, f_ll = F32_INIT,
    u_def = U32_INIT, f_def = F32_INIT,
}

local seen = {}
local slave_seen = {}
local connected = false
pipe(master.events, function(ev)
    if ev.state == "ConnectedState" then connected = true end
end)
pipe(master, function(msg)
    for k, v in pairs(msg) do seen[k] = v end
end)
pipe(slave, function(msg)
    for k, v in pairs(msg) do slave_seen[k] = v end
end)

local function all_values(t, u, f)
    for _, name in ipairs { "u_bb", "u_bl", "u_lb", "u_ll", "u_def" } do
        if t[name] ~= u then return false end
    end
    for _, name in ipairs { "f_bb", "f_bl", "f_lb", "f_ll", "f_def" } do
        if t[name] ~= f then return false end
    end
    return true
end

wait_for("master connected", function() return connected end)
wait_for("initial values polled", function() return all_values(seen, U32_INIT, F32_INIT) end)

local py = os.tmpname()
do
    local f = assert(io.open(py, "w"))
    f:write([==[
import sys
from pymodbus.client import ModbusTcpClient
from pymodbus.client.mixin import ModbusClientMixin as M

port = int(sys.argv[1])
u32_init = int(sys.argv[2], 0)
f32_init = float(sys.argv[3])
u32_new = int(sys.argv[4], 0)
f32_new = float(sys.argv[5])
U, F = M.DATATYPE.UINT32, M.DATATYPE.FLOAT32

def bswap16(r):
    return ((r >> 8) | ((r & 0xFF) << 8)) & 0xFFFF

def expected(value, dtype, byte, word):
    regs = M.convert_to_registers(value, dtype, word_order=word)
    if byte == "little":
        regs = [bswap16(r) for r in regs]
    return regs

cases = [
    ("u_bb", 0, U, "big", "big"),
    ("u_bl", 2, U, "big", "little"),
    ("u_lb", 4, U, "little", "big"),
    ("u_ll", 6, U, "little", "little"),
    ("f_bb", 8, F, "big", "big"),
    ("f_bl", 10, F, "big", "little"),
    ("f_lb", 12, F, "little", "big"),
    ("f_ll", 14, F, "little", "little"),
    # entries without an explicit packing default to big/big
    ("u_def", 16, U, "big", "big"),
    ("f_def", 18, F, "big", "big"),
]
init = {"u": u32_init, "f": f32_init}
new = {"u": u32_new, "f": f32_new}

client = ModbusTcpClient("127.0.0.1", port=port)
assert client.connect(), "connect failed"
r = client.read_holding_registers(0, count=20, device_id=1)
assert not r.isError(), str(r)
regs = r.registers
for name, addr, dtype, byte, word in cases:
    v = init[name[0]]
    want = expected(v, dtype, byte, word)
    got = regs[addr:addr + 2]
    assert got == want, "%s: wire %s != pymodbus %s" % (
        name, [hex(x) for x in got], [hex(x) for x in want])
    decoded = got
    if byte == "little":
        decoded = [bswap16(x) for x in decoded]
    back = M.convert_from_registers(decoded, dtype, word_order=word)
    assert back == v, "%s: pymodbus decoded %r != %r" % (name, back, v)
print("PYMODBUS READ OK", flush=True)

for name, addr, dtype, byte, word in cases:
    v = new[name[0]]
    rr = client.write_registers(addr, expected(v, dtype, byte, word), device_id=1)
    assert not rr.isError(), "%s: write failed %s" % (name, rr)
print("PYMODBUS WRITE OK", flush=True)
client.close()
]==])
    f:close()
end

local proc = Process {
    program = "python3",
    arguments = { py, tostring(PORT),
        string.format("0x%X", U32_INIT), tostring(F32_INIT),
        string.format("0x%X", U32_NEW), tostring(F32_NEW) },
    merge_stderr = true,
}
local py_out, py_code = "", nil
pipe(proc, function(m)
    if m.stdout then py_out = py_out .. m.stdout end
end)
pipe(proc.events, function(ev)
    if ev.finished then py_code = ev.exit_code end
end)
wait_for("pymodbus finished", function() return py_code ~= nil end, 10000)
assert(py_code == 0, "pymodbus script failed:\n" .. py_out)
assert(py_out:find("PYMODBUS READ OK", 1, true), "missing READ OK:\n" .. py_out)
assert(py_out:find("PYMODBUS WRITE OK", 1, true), "missing WRITE OK:\n" .. py_out)

wait_for("pymodbus writes decoded by the slave", function()
    return all_values(slave_seen, U32_NEW, F32_NEW)
end, 3000)
wait_for("pymodbus writes polled by the master", function()
    return all_values(seen, U32_NEW, F32_NEW)
end, 3000)

os.remove(py)
log.info("modbus_pymodbus OK")
shutdown()
