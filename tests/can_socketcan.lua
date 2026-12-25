-- SocketCAN backend over the local vcan0 interface: classic/FD frames, kernel
-- filters and frame validation. Skips cleanly when vcan0 is not present.
--
-- Run with:
--   build/bin/radapter tests/can_socketcan.lua

local os = require "os"

local probe = io.open("/sys/class/net/vcan0/type", "r")
local present = probe ~= nil
if probe then
    probe:close()
end
if not present then
    log.info("can_socketcan: skipped (no vcan0)")
    os.exit(0)
end

local function fail(msg)
    log.error("can_socketcan FAILED: {}", msg)
    os.exit(1)
end

local function matching(list, pred)
    local out = {}
    for _, msg in ipairs(list) do
        if pred(msg) then out[#out + 1] = msg end
    end
    return out
end

local function wait_for(list, pred, ms)
    local left = ms
    while left > 0 do
        local found = matching(list, pred)
        if #found > 0 then
            return found[1]
        end
        sleep(20)
        left = left - 20
    end
    return nil
end

local function new_can()
    return CAN { plugin = "socketcan", device = "vcan0", bitrate = 500000, can_fd = true, data_bitrate = 2000000 }
end

local a = new_can()
local b = new_can()
local got = {}
pipe(b, function(msg) got[#got + 1] = msg end)
sleep(200)

a { frame_id = 0x123, payload = "\x01\x02\x03" }
local classic = wait_for(got, function(m) return m.frame_id == 0x123 end, 2000)
if not classic or classic.payload ~= bytes("\x01\x02\x03") then
    fail("classic frame: " .. json_encode(classic))
end
log.info("PASS classic")

a { frame_id = 0x1abcdef, extended_id = true, payload = string.rep("\x5a", 64),
    can_fd = true, bitrate_switch = true }
local fd = wait_for(got, function(m) return m.frame_id == 0x1abcdef end, 2000)
if not fd or fd.extended_id ~= true or fd.can_fd ~= true or fd.bitrate_switch ~= true or #fd.payload ~= 64 then
    fail("fd frame: " .. json_encode(fd))
end
log.info("PASS fd extended")

a { frame_id = 0x7ff }
local empty = wait_for(got, function(m) return m.frame_id == 0x7ff end, 2000)
if not empty or #empty.payload ~= 0 then
    fail("empty frame: " .. json_encode(empty))
end
log.info("PASS empty")

local filtered = CAN {
    plugin = "socketcan", device = "vcan0", bitrate = 500000,
    filters = { { id = 0x300, mask = 0x7f0, match = "normal", type = "data" } },
}
local fgot = {}
pipe(filtered, function(msg) fgot[#fgot + 1] = msg end)
sleep(200)
a { frame_id = 0x300, payload = "\x09" }
a { frame_id = 0x310, payload = "\x0a" }
a { frame_id = 0x300, payload = "\x0b", extended_id = true }
local hit = wait_for(fgot, function(m) return m.frame_id == 0x300 end, 2000)
sleep(200)
if not hit or #matching(fgot, function(m) return m.frame_id == 0x300 end) ~= 1
    or #matching(fgot, function(m) return m.frame_id == 0x310 end) ~= 0 then
    fail("filter got: " .. json_encode(fgot))
end
log.info("PASS filter")

local ok, err = pcall(function() a { frame_id = 0x1234, payload = "\x01" } end)
if ok or not tostring(err):find("does not fit") then
    fail("standard id range: " .. tostring(err))
end
ok, err = pcall(function() a { frame_id = 0x123, payload = string.rep("\x01", 9) } end)
if ok or not tostring(err):find("too large") then
    fail("classic payload max: " .. tostring(err))
end
log.info("PASS validation")

a:shutdown():await()
b:shutdown():await()
filtered:shutdown():await()
log.info("can_socketcan OK")
os.exit(0)
