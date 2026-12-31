-- slcan builtin CAN backend end to end against a pseudo-terminal pretending
-- to be a LAWICEL SLCAN adapter: the init command stream, classic frames in
-- both identifier formats (data and remote), unsolicited frames, a rejected
-- frame, a frame the device never answers, the busy-port refusal and filters.

local os = require "os"

local peer_py = [[
import os, pty, tty

m, s = pty.openpty()
tty.setraw(m)
tty.setraw(s)
print(os.ttyname(s), flush=True)

def out(text):
    print(text, flush=True)

buf = b""
while True:
    try:
        data = os.read(m, 4096)
    except OSError:
        break
    if not data:
        break
    buf += data
    while b"\r" in buf:
        line, buf = buf.split(b"\r", 1)
        text = line.decode("ascii", "replace")
        out("CMD " + text)
        if len(text) >= 5 and text[0] in "tTrR":
            if text.startswith("t1FF"):
                os.write(m, b"\x07")
            elif text.startswith("t2FF"):
                pass
            else:
                os.write(m, b"\r")
                out("TX " + text)
                os.write(m, line + b"\r")
        else:
            os.write(m, b"\r")
            if text == "O":
                for frame in (b"t7FF2BEEF", b"t2001AA", b"t2101BB", b"T000002001CC"):
                    os.write(m, frame + b"\r")
]]

local peer = Process { program = "python3", arguments = { "-c", peer_py } }

local peer_out = ""
local pending = ""
local started = false

local function check(cond, what)
    if not cond then
        error("FAIL: " .. what .. "\npeer output:\n" .. peer_out, 0)
    end
    log.info("PASS: {}", what)
end

local received = {}
local can_events = {}

local function commands_seen()
    local list = {}
    for line in peer_out:gmatch("[^\n]+") do
        local cmd = line:match("^CMD (.*)$")
        if cmd then list[#list + 1] = cmd end
    end
    return list
end

local function sent_seen(text)
    for line in peer_out:gmatch("[^\n]+") do
        if line == "TX " .. text then return true end
    end
    return false
end

local function find_frame(id)
    for _, frame in ipairs(received) do
        if frame.frame_id == id then
            return frame
        end
    end
    return nil
end

local function errors()
    local out = {}
    for _, ev in ipairs(can_events) do
        if ev.error then out[#out + 1] = ev.error end
    end
    return out
end

local function wait_for(pred, ms)
    local left = ms
    while left > 0 do
        if pred() then return true end
        sleep(20)
        left = left - 20
    end
    return pred()
end

local done = false
after(12000, function()
    if not done then
        log.error("can_slcan timed out\npeer output:\n{}", peer_out)
        os.exit(1)
    end
end)

local function start(path)
    local can = CAN { plugin = "slcan", device = path, bitrate = 500000 }
    pipe(can, function(frame) received[#received + 1] = frame end)
    pipe(can.events, function(ev) can_events[#can_events + 1] = ev end)

    check(wait_for(function()
        local cmds = commands_seen()
        return #cmds > 0 and cmds[#cmds] == "O"
    end, 4000), "the device answers the init stream")
    check(table.concat(commands_seen(), ",") == "C,H0,M0,A0,S6,O",
        "init command sequence, got " .. table.concat(commands_seen(), ","))

    local ok, err = pcall(function()
        return CAN { plugin = "slcan", device = path, can_fd = true }
    end)
    check(not ok and tostring(err):find("classic CAN only", 1, true) ~= nil,
        "can_fd is rejected: " .. tostring(err))

    ok, err = pcall(function()
        return CAN { plugin = "slcan", device = path, bitrate = 123456 }
    end)
    check(not ok and tostring(err):find("no SLCAN bitrate code", 1, true) ~= nil,
        "an unrepresentable bitrate is rejected: " .. tostring(err))

    ok, err = pcall(function()
        return CAN { plugin = "slcan", device = path, bitrate = 500000 }
    end)
    check(not ok, "a second worker on the same port is refused")
    check(tostring(err):find("already in use", 1, true) ~= nil,
        "the refusal names the busy port: " .. tostring(err))

    check(wait_for(function() return find_frame(0x7FF) ~= nil end, 2000),
        "unsolicited classic frame from the device arrives")
    local beacon = find_frame(0x7FF)
    check(beacon.frame_type == "data" and beacon.can_fd == false and beacon.extended_id == false
        and beacon.payload == bytes("\xBE\xEF"), "beacon frame flags and payload")

    can { frame_id = 0x123, payload = "\xDE\xAD\xBE\xEF" }
    check(wait_for(function() return find_frame(0x123) ~= nil end, 2000), "classic frame is echoed")
    local classic = find_frame(0x123)
    check(classic.frame_type == "data" and classic.can_fd == false
        and classic.extended_id == false and classic.payload == bytes("\xDE\xAD\xBE\xEF"),
        "classic frame flags and payload: " .. json_encode(classic))
    check(wait_for(function() return sent_seen("t1234DEADBEEF") end, 1000),
        "device saw the encoded classic frame")

    can { frame_id = 0x12345678, extended_id = true, payload = "\x01\x02" }
    check(wait_for(function() return find_frame(0x12345678) ~= nil end, 2000),
        "extended frame is echoed")
    local ext = find_frame(0x12345678)
    check(ext.extended_id == true and ext.frame_type == "data"
        and ext.payload == bytes("\x01\x02"), "extended frame flags and payload: " .. json_encode(ext))
    check(wait_for(function() return sent_seen("T1234567820102") end, 1000),
        "device saw the encoded extended frame")

    can { frame_id = 0x321, payload = "\x00", frame_type = "request" }
    check(wait_for(function() return find_frame(0x321) ~= nil end, 2000),
        "standard remote request is echoed")
    local rtr = find_frame(0x321)
    check(rtr.frame_type == "request" and rtr.extended_id == false
        and rtr.payload == bytes("\x00"), "remote request flags and payload: " .. json_encode(rtr))
    check(wait_for(function() return sent_seen("r3211") end, 1000),
        "device saw the encoded remote request")

    can { frame_id = 0x1234567, extended_id = true, frame_type = "request", payload = "" }
    check(wait_for(function() return find_frame(0x1234567) ~= nil end, 2000),
        "extended remote request is echoed")
    local ertr = find_frame(0x1234567)
    check(ertr.frame_type == "request" and ertr.extended_id == true
        and #ertr.payload == 0, "extended remote request flags: " .. json_encode(ertr))
    check(wait_for(function() return sent_seen("R012345670") end, 1000),
        "device saw the encoded extended remote request")

    check(#errors() == 0, "no CAN worker errors: " .. table.concat(errors(), "; "))

    can { frame_id = 0x1FF, payload = "\x00" }
    check(wait_for(function()
        for _, err in ipairs(errors()) do
            if err:find("no acknowledgement", 1, true) then return true end
        end
        return false
    end, 2000), "a frame the bus did not acknowledge is reported")
    local rejected = 0
    for _, err in ipairs(errors()) do
        if err:find("no acknowledgement", 1, true) then rejected = rejected + 1 end
    end
    check(rejected == 1, "exactly one error per rejected frame, got " .. rejected)
    can { frame_id = 0x1FE, payload = "\x07" }
    check(wait_for(function() return find_frame(0x1FE) ~= nil end, 2000),
        "the connection stays alive after a rejected frame")

    can { frame_id = 0x2FF, payload = "\x01" }
    check(wait_for(function()
        for _, err in ipairs(errors()) do
            if err:find("got no reply", 1, true) then return true end
        end
        return false
    end, 2000), "a frame the device never answers times out")
    can { frame_id = 0x2FE, payload = "\x02" }
    check(wait_for(function() return find_frame(0x2FE) ~= nil end, 2000),
        "the next frame goes out after a timed out one")

    can:shutdown():await()

    local filtered = CAN {
        plugin = "slcan", device = path, bitrate = 500000,
        filters = { { id = 0x200, mask = 0x7f0, match = "normal", type = "data" } },
    }
    local fgot = {}
    pipe(filtered, function(frame) fgot[#fgot + 1] = frame end)
    check(wait_for(function() return #fgot >= 1 end, 4000),
        "the filtered worker receives the matching frame")
    sleep(200)
    check(#fgot == 1 and fgot[1].frame_id == 0x200 and fgot[1].extended_id == false
        and fgot[1].payload == bytes("\xAA"),
        "the filter passes only the matching standard frame: " .. json_encode(fgot))
    filtered:shutdown():await()

    done = true
    log.info("can_slcan OK")
    peer:Terminate()
    shutdown()
end

pipe(peer, function(chunk)
    local out = (chunk.stdout or "")
    peer_out = peer_out .. out .. (chunk.stderr or "")
    if started then
        return
    end
    pending = pending .. out
    local path = pending:match("^(/dev/%S+)")
    if path then
        started = true
        start(path)
    end
end)
