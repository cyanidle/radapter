-- STDIO worker edge cases: stream (pipe/pty) input and output, clean child
-- shutdown so the stream handles also close, a directory as stdin, /dev/null
-- and /dev/full, and closed stdin/stdout descriptors.

local os = require "os"
local lfs = require "lfs"

after(20000, function()
    log.error("stdio_edge test timed out")
    os.exit(1)
end)

local EXE = app_info().executable

local root = os.tmpname()
os.remove(root)
assert(lfs.mkdir(root), "cannot mkdir " .. root)

local function write(path, text)
    local f = assert(io.open(path, "w"))
    f:write(text)
    f:close()
end

local function read(path)
    local f = assert(io.open(path, "r"))
    local text = f:read("*a")
    f:close()
    return text
end

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function run_sh(cmd)
    local proc = Process { program = "/bin/sh", arguments = { "-c", cmd }, merge_stderr = true }
    local out, code = "", nil
    pipe(proc, function(m)
        if m.stdout then out = out .. m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then code = ev.exit_code end
    end)
    return proc, function() return out end, function() return code end
end

-- 1. child exits on its own after echoing: stdin/stdout are pipes and the
--    writes must drain before the process goes away
do
    local child = root .. "/clean.lua"
    write(child, [[
local s = STDIO{framing="line", protocol="text"}
pipe(s, function(m)
    s("echo:" .. m)
    after(50, shutdown)
end)
after(3000, shutdown)
]])
    local proc = Process {
        program = EXE, arguments = { child },
        binary = { framing = "line", protocol = "text" },
    }
    local got, finished
    pipe(proc, function(m) got = m end)
    pipe(proc.events, function(ev)
        if ev.started then proc "ping" end
        if ev.finished then finished = true end
    end)
    wait_for("pipe reply", function() return got ~= nil end)
    assert(got == "echo:ping", "unexpected pipe reply: " .. tostring(got))
    wait_for("pipe child exit", function() return finished == true end)
    log.info("stdio stream roundtrip OK")
end

-- 2. a large write immediately followed by shutdown: the output handle closes
--    once the pending writes drain
do
    local child = root .. "/big.lua"
    write(child, [[
local s = STDIO{framing="line", protocol="text"}
s(string.rep("x", 512 * 1024))
shutdown()
]])
    local py = root .. "/count.py"
    write(py, [[
import sys
n = len(sys.stdin.buffer.read())
print("BYTES %d" % n)
sys.exit(0 if n >= 512 * 1024 else 1)
]])
    local _, out, code = run_sh(string.format("%q %q | python3 %q", EXE, child, py))
    wait_for("pending write child exit", function() return code() ~= nil end)
    assert(code() == 0, "big write lost data: " .. out())
    assert(out():find("BYTES 524288", 1, true) or out():find("BYTES 524289", 1, true)
        or out():find("BYTES 524300", 1, true), "unexpected byte count: " .. out())
    log.info("stdio pending write OK")
end

-- 3. a directory is neither a stream nor a file: input is disabled
do
    local child = root .. "/dir.lua"
    local indir = root .. "/indir"
    assert(lfs.mkdir(indir), "cannot mkdir " .. indir)
    local err = root .. "/dir.err"
    write(child, [[
log.set_level("D")
local s = STDIO{framing="line", protocol="text"}
s "dropped"
after(300, shutdown)
]])
    local _, out, code = run_sh(string.format("%q %q < %q > /dev/null 2> %q", EXE, child, indir, err))
    wait_for("dir child exit", function() return code() ~= nil end)
    assert(code() == 0, "dir stdin child failed: " .. out())
    local text = read(err)
    assert(text:find("stdin is not a stream or file", 1, true),
        "expected stdin disabled note in: " .. text)
    log.info("stdio stdin directory OK")
end

-- 3b. a file that fails the read reports the stdin error
do
    local child = root .. "/mem.lua"
    local err = root .. "/mem.err"
    write(child, [[
local s = STDIO{framing="line", protocol="text"}
after(300, shutdown)
]])
    local _, out, code = run_sh(string.format("%q %q < /proc/self/mem > /dev/null 2> %q", EXE, child, err))
    wait_for("mem child exit", function() return code() ~= nil end)
    assert(code() == 0, "mem stdin child failed: " .. out())
    local text = read(err)
    assert(text:find("stdin read error", 1, true), "expected stdin read error in: " .. text)
    log.info("stdio stdin read error OK")
end

-- 4. stdout on /dev/full reports the write failure
do
    local child = root .. "/full.lua"
    local err = root .. "/full.err"
    write(child, [[
local s = STDIO{framing="line", protocol="text"}
s "hello"
after(300, shutdown)
]])
    local _, out, code = run_sh(string.format("%q %q < /dev/null > /dev/full 2> %q", EXE, child, err))
    wait_for("full child exit", function() return code() ~= nil end)
    assert(code() == 0, "dev/full child failed: " .. out())
    local text = read(err)
    assert(text:find("stdout write error", 1, true), "expected stdout write error in: " .. text)
    log.info("stdio stdout write error OK")
end

-- 5. /dev/null on both sides: input hits EOF right away, output is a plain file
do
    local child = root .. "/null.lua"
    local err = root .. "/null.err"
    write(child, [[
local s = STDIO{framing="line", protocol="text"}
s "hello"
pipe(s.events, function(ev)
    if ev.closed then after(100, shutdown) end
end)
after(2000, function() error("no closed event") end)
]])
    local _, out, code = run_sh(string.format("%q %q < /dev/null > /dev/null 2> %q", EXE, child, err))
    wait_for("null child exit", function() return code() ~= nil end)
    assert(code() == 0, "/dev/null child failed: " .. out())
    local text = read(err)
    assert(text:find("stdin closed", 1, true), "expected stdin closed in: " .. text)
    log.info("stdio /dev/null OK")
end

-- 6. stdin and stdout closed: the descriptors are reopened to /dev/null so libuv's
--    internal fds never land on 0..2; the worker sees EOF on input and discards output
do
    local child = root .. "/fds.lua"
    local err = root .. "/fds.err"
    write(child, [[
local s = STDIO{framing="line", protocol="text"}
s "dropped"
pipe(s.events, function(ev)
    if ev.closed then after(100, shutdown) end
end)
after(2000, function() error("no closed event") end)
]])
    local cmd = string.format("%q %q 0<&- 1>&- 2> %q", EXE, child, err)
    local _, out, code = run_sh(cmd)
    wait_for("closed fds child exit", function() return code() ~= nil end)
    assert(code() == 0, string.format("closed fds child failed (exit %s): %s%s",
        tostring(code()), out(), read(err)))
    local text = read(err)
    assert(text:find("stdin closed", 1, true), "expected stdin closed in: " .. text)
    assert(not text:find("stdout write error", 1, true),
        "unexpected stdout write error in: " .. text)
    log.info("stdio closed descriptors OK")
end

-- 7. stdin/stdout on a pty take the uv_tty path
do
    local child = root .. "/pty_child.lua"
    local driver = root .. "/pty_driver.py"
    write(child, [[
local s = STDIO{framing="line", protocol="text"}
pipe(s, function(m)
    s("echo:" .. m)
    after(50, shutdown)
end)
after(3000, shutdown)
]])
    write(driver, [[
import os, pty, select, subprocess, sys, time
exe, script = sys.argv[1], sys.argv[2]
master, slave = pty.openpty()
p = subprocess.Popen([exe, script], stdin=slave, stdout=slave,
                     stderr=subprocess.DEVNULL, close_fds=True)
os.close(slave)
os.write(master, b"hello\n")
data = b""
deadline = time.time() + 4
while b"echo:hello" not in data and time.time() < deadline:
    r, _, _ = select.select([master], [], [], 0.1)
    if not r:
        continue
    try:
        chunk = os.read(master, 4096)
    except OSError:
        break
    if not chunk:
        break
    data += chunk
try:
    rc = p.wait(timeout=3)
except subprocess.TimeoutExpired:
    p.kill()
    rc = -1
ok = b"echo:hello" in data and rc == 0
print("PTY OK" if ok else "PTY FAIL rc=%d data=%r" % (rc, data))
sys.exit(0 if ok else 1)
]])
    local _, out, code = run_sh(string.format("python3 %q %q %q", driver, EXE, child))
    wait_for("pty child exit", function() return code() ~= nil end)
    assert(code() == 0, "pty stage failed: " .. out())
    log.info("stdio pty roundtrip OK")
end

log.info("stdio_edge OK")
shutdown()
