-- Modbus master fault paths against scripted TCP servers: response timeouts,
-- queue overflow (pop_first and pop_last, reads and writes), write retries,
-- malformed / mismatched / truncated / exception responses, and connection
-- drops with the resulting reconnect events. Self-checking.

local os = require "os"

after(20000, function()
    log.error("modbus_faults timed out")
    os.exit(1)
end)

local logs = {}
log.set_handler(function(msg)
    logs[#logs + 1] = tostring(msg.msg)
end)

local function mark()
    return #logs
end

local function logged(pattern, from)
    for i = (from or 1), #logs do
        if logs[i]:find(pattern, 1, true) then return true end
    end
    return false
end

local function wait_log(pattern, from, ms)
    for _ = 1, math.floor((ms or 4000) / 20) do
        if logged(pattern, from) then return true end
        sleep(20)
    end
    error("timed out waiting for log: " .. pattern)
end

local SILENT_PORT = 11901
local silent_py = [[
import socket, sys, threading
port = int(sys.argv[1])
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('127.0.0.1', port))
s.listen(16)
print('READY', flush=True)
def serve(c):
    try:
        while True:
            if not c.recv(4096):
                break
    except Exception:
        pass
    finally:
        c.close()
while True:
    c, _ = s.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
]]

local FAULT_PORT = 11902
local fault_py = [==[
import socket, sys, threading, time
port = int(sys.argv[1])
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('127.0.0.1', port))
s.listen(16)
print('READY', flush=True)
conn_no = [0]

def read_req(c):
    hdr = b''
    while len(hdr) < 6:
        d = c.recv(6 - len(hdr))
        if not d:
            return None
        hdr += d
    ln = (hdr[4] << 8) | hdr[5]
    body = b''
    while len(body) < ln:
        d = c.recv(ln - len(body))
        if not d:
            return None
        body += d
    return hdr + body

def serve(c):
    conn_no[0] += 1
    n = conn_no[0]
    try:
        req = read_req(c)
        if req is None:
            return
        tx, unit, fc = req[0:2], req[6:7], req[7:8]
        if n == 1:
            c.sendall(tx + b'\x00\x00\x00\x01' + unit)
            time.sleep(0.3)
            return
        if n == 2:
            return
        i = 0
        while req is not None:
            i += 1
            tx, unit, fc = req[0:2], req[6:7], req[7:8]
            if i == 1:
                bad = bytes([tx[0] ^ 0xff, tx[1]])
                c.sendall(bad + b'\x00\x00\x00\x05' + unit + fc + b'\x02\x00\x07')
            elif i == 2:
                c.sendall(tx + b'\x00\x00\x00\x04' + unit + fc + b'\x04\x00')
            elif i == 3:
                c.sendall(tx + b'\x00\x00\x00\x03' + unit + bytes([fc[0] | 0x80, 2]))
            else:
                c.sendall(tx + b'\x00\x00\x00\x05' + unit + fc + b'\x02\x00\x07')
            req = read_req(c)
    except Exception:
        pass
    finally:
        try:
            c.close()
        except Exception:
            pass

while True:
    c, _ = s.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
]==]

local silent = Process { program = "python3", arguments = { "-c", silent_py, tostring(SILENT_PORT) } }
local fault = Process { program = "python3", arguments = { "-c", fault_py, tostring(FAULT_PORT) } }
local function ready_promise(proc)
    return match_msg(proc, function(m) return m.stdout and m.stdout:find("READY", 1, true) end)
end
local silent_ready = ready_promise(silent)
local fault_ready = ready_promise(fault)
assert(silent_ready:await(), "silent server did not start")
assert(fault_ready:await(), "fault server did not start")

-- ---------------------------------------------------------------------------
-- a silent server: response timeouts and read-queue overflow (pop_first)
-- ---------------------------------------------------------------------------
do
    local m0 = mark()
    local master = ModbusMaster {
        device = TcpModbusDevice {
            host = "127.0.0.1", port = SILENT_PORT, frame_gap = 5,
            max_read_queue = 1, max_write_queue = 1,
            on_read_overflow = "pop_first", on_write_overflow = "pop_first",
        },
        slave_id = 1, poll_rate = 30, response_time = 200, write_retries = 0,
        registers = { holding = { a = { index = 0 } } },
    }
    wait_log("read overflow", m0, 3000)
    wait_log("Response timeout", m0, 3000)
    wait_log("Error reading: Removed from queue", m0, 3000)
    -- three quick writes overflow the one-slot write queue
    master { a = 1 }
    master { a = 2 }
    master { a = 3 }
    wait_log("write overflow", m0, 3000)
    wait_log("error writing 'a'", m0, 3000)
    wait_log("could not write 'a' for 0 times", m0, 3000)
    master:destroy()
end

-- ---------------------------------------------------------------------------
-- the same with pop_last on both queues
-- ---------------------------------------------------------------------------
do
    local m0 = mark()
    local master = ModbusMaster {
        device = TcpModbusDevice {
            host = "127.0.0.1", port = SILENT_PORT, frame_gap = 5,
            max_read_queue = 1, max_write_queue = 1,
            on_read_overflow = "pop_last", on_write_overflow = "pop_last",
        },
        slave_id = 1, poll_rate = 30, response_time = 200, write_retries = 0,
        registers = { holding = { a = { index = 0 } } },
    }
    wait_log("read overflow", m0, 3000)
    wait_log("Response timeout", m0, 3000)
    master { a = 1 }
    master { a = 2 }
    master { a = 3 }
    wait_log("write overflow", m0, 3000)
    wait_log("error writing 'a'", m0, 3000)
    wait_log("could not write 'a' for 0 times", m0, 3000)
    master:destroy()
end

-- ---------------------------------------------------------------------------
-- fault server: bad MBAP length, mid-request close, wrong transaction,
-- truncated response, exception response, then a good response
-- ---------------------------------------------------------------------------
do
    local m0 = mark()
    local events = {}
    local master = ModbusMaster {
        device = TcpModbusDevice {
            host = "127.0.0.1", port = FAULT_PORT, frame_gap = 5, reconnect_timeout_ms = 50,
        },
        slave_id = 1, poll_rate = 80, response_time = 150, write_retries = 0,
        registers = { holding = { a = { index = 0 } } },
    }
    pipe(master.events, function(ev)
        events[#events + 1] = ev.state
    end)
    local got = match_msg(master, function(m) return m.a == 7 end):await(8000)
    assert(got, "the valid response after the fault sequence arrives")
    assert(logged("bad MBAP length 1", m0), "invalid MBAP length reported")
    assert(logged("disconnected", m0), "mid-request close reported")
    assert(logged("MODBUS_ERROR_LENGTH", m0), "truncated response reported")
    assert(logged("Modbus exception", m0), "exception response reported")
    local saw_up, saw_down = false, false
    for _, s in ipairs(events) do
        if s == "ConnectedState" then saw_up = true end
        if s == "UnconnectedState" then saw_down = true end
    end
    assert(saw_up and saw_down, "connection events: " .. json_encode(events))
    master:destroy()
end

silent:Terminate()
fault:Terminate()
log.set_handler(nil)
log.info("modbus_faults OK")
shutdown()
