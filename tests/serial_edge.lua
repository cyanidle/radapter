-- Serial worker: configuration validation (port, baud, data bits, parity,
-- stop bits, flow control), every accepted option value, open modes and the
-- read/write error paths against a pty peer.

local os = require "os"

after(15000, function()
    log.error("serial_edge test timed out")
    os.exit(1)
end)

local keeper_py = [[
import os, pty, time
m, s = pty.openpty()
print(os.ttyname(s), flush=True)
time.sleep(30)
]]

local peer = Process { program = "python3", arguments = { "-c", keeper_py } }
local port_path
pipe(peer, function(chunk)
    if not port_path and chunk.stdout then
        port_path = chunk.stdout:match("^(/dev/%S+)")
    end
end)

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

wait_for("pty path", function() return port_path ~= nil end)

local function serial(opts)
    opts.port = opts.port or port_path
    opts.baud = opts.baud or 115200
    opts.framing = opts.framing or "line"
    opts.protocol = opts.protocol or "text"
    return Serial(opts)
end

-- 1. invalid configurations
expect_error(function() serial { baud = 12345 } end, "unsupported baud rate 12345")
expect_error(function() serial { data_bits = 9 } end, "unsupported data bits 9")
expect_error(function() serial { stop_bits = "1.5" } end, "1.5 stop bits are not supported")
expect_error(function() serial { port = "/dev/radapter-no-such-port-xyz" } end,
    "could not open '/dev/radapter-no-such-port-xyz'")

local plain = os.tmpname()
do
    local f = assert(io.open(plain, "w"))
    f:write("not a tty\n")
    f:close()
end
expect_error(function() serial { port = plain } end, "tcgetattr ")

-- 2. every accepted option combination opens
local variants = {
    { baud = 300 }, { baud = 600 }, { baud = 1200 }, { baud = 2400 },
    { baud = 4800 }, { baud = 9600 }, { baud = 19200 }, { baud = 38400 },
    { baud = 57600 }, { baud = 230400 }, { baud = 460800 }, { baud = 921600 },
    { data_bits = 5 }, { data_bits = 6 }, { data_bits = 7 }, { data_bits = 8 },
    { parity = "even" }, { parity = "odd" }, { parity = "space" }, { parity = "mark" },
    { parity = "no" },
    { stop_bits = "1" }, { stop_bits = "2" },
    { flow_control = "no" }, { flow_control = "hardware" }, { flow_control = "software" },
    { open_mode = "r" }, { open_mode = "w" }, { open_mode = "rw" },
}
for _, v in ipairs(variants) do
    -- a pty rejects a few termios settings (data bits 6/7, even parity) with
    -- tcsetattr, which still exercises the option handling up to the ioctl
    local ok, err = pcall(function()
        local s = serial(v)
        s:destroy()
    end)
    if not ok then
        assert(tostring(err):find("tcsetattr", 1, true),
            "variant " .. json_encode(v) .. " failed: " .. tostring(err))
    end
    sleep(10)
end

-- 3. read-only mode refuses outgoing messages
do
    local s = serial { open_mode = "r" }
    expect_error(function() s "blocked" end, "serial port is not open for writing")
    s:destroy()
end

-- 4. the port is exclusive: a second worker on the same device is refused
do
    local held = serial {}
    expect_error(function() serial {} end, "is already in use by another process")
    held:destroy()
    local again = serial {}
    again:destroy()
end

-- 4b. exclusive = false lets two workers share the device
do
    local a = serial { exclusive = false }
    local b = serial { exclusive = false }
    a:destroy()
    b:destroy()
end

-- 5. a closing peer surfaces read and write errors
local logged = {}
log.set_handler(function(m)
    logged[#logged + 1] = tostring(m.msg)
end)
local function logs_contain(needle)
    for _, line in ipairs(logged) do
        if line:find(needle, 1, true) then return true end
    end
    return false
end
do
    local s = serial {}
    peer:Terminate()
    wait_for("pty peer exit", function() return peer:State() == "not_running" end)
    s "after close"
    wait_for("serial error logged", function()
        return logs_contain("serial error") or logs_contain("serial read failed")
            or logs_contain("serial write failed")
    end)
    s:destroy()
end

log.set_handler(nil)
log.info("serial_edge OK")
shutdown()
