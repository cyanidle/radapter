-- --gui-record and --gui-replay, window-close auto quit (--gui vs
-- --gui-no-auto-quit) and the recording save error: child radapter processes
-- driven with the QML views in tests/gui_record/. Skips when the build has no
-- GUI plugin. Run with QT_QPA_PLATFORM=offscreen.

local os = require "os"
local lfs = require "lfs"

local gui = find_plugin("gui")
if not gui or gui == "" then
    log.info("no gui plugin in this build — skipping gui_record")
    shutdown()
    return
end

local EXE = app_info().executable
local dir = SCRIPT_DIR .. "/gui_record"

after(30000, function()
    log.error("gui_record timed out")
    os.exit(1)
end)

local function wait_for(what, fn, ms)
    for _ = 1, math.floor((ms or 10000) / 20) do
        if fn() then return true end
        sleep(20)
    end
    error("timed out waiting for " .. what)
end

local function spawn(args)
    local proc = Process { program = EXE, arguments = args, merge_stderr = true }
    local buf = ""
    local exit_code
    pipe(proc, function(m)
        if m.stdout then buf = buf .. m.stdout end
    end)
    pipe(proc.events, function(ev)
        if ev.finished then exit_code = ev.exit_code end
    end)
    return proc, function() return buf end, function() return exit_code end
end

local out_dir = os.tmpname()
os.remove(out_dir)
assert(lfs.mkdir(out_dir), "cannot mkdir " .. out_dir)

-- 1. record: the run writes its recording on shutdown
local rec_path = out_dir .. "/rec.json"
do
    local proc, out, code = spawn({
        "--gui", "--gui-record", rec_path, dir .. "/rec.lua",
    })
    wait_for("recording child finishes", function() return proc:State() == "not_running" end, 12000)
    assert(code() == 0, "record child exit code: " .. tostring(code()))
    assert(out():find("CHILD RECORDED", 1, true), "record child output: " .. out())
    assert(out():find("# --gui-record: recording to", 1, true), "record start line: " .. out())
    local text = ""
    local f = io.open(rec_path, "r")
    assert(f, "recording file was not written: " .. out())
    text = f:read("*a")
    f:close()
    for _, kind in ipairs({ '"note"', '"mousePress"', '"mouseRelease"' }) do
        assert(text:find(kind, 1, true), "recording lacks " .. kind .. ": " .. text:sub(1, 400))
    end
    assert(text:find("loaded", 1, true), "radapter.note marker missing: " .. text:sub(1, 400))
end

-- 2. replay: the recorded clicks drive the second run and it exits on its own
do
    local proc, out, code = spawn({
        "--gui", "--gui-replay", rec_path, dir .. "/replay.lua",
    })
    wait_for("replay child finishes", function() return proc:State() == "not_running" end, 12000)
    assert(code() == 0, "replay child exit code: " .. tostring(code()))
    assert(out():find("CHILD CLICKED", 1, true), "replay did not click: " .. out())
    assert(not out():find("# --gui-replay error", 1, true), "replay error: " .. out())
end

-- 3. a missing replay file reports the error and still exits cleanly
do
    local proc, out = spawn({
        "--gui", "--gui-replay", out_dir .. "/missing.json", dir .. "/replay.lua",
    })
    wait_for("bad replay child finishes", function() return proc:State() == "not_running" end, 12000)
    assert(out():find("# --gui-replay error", 1, true), "missing replay error: " .. out())
end

-- 4. an unwritable recording path reports the save error at exit
do
    local proc, out = spawn({
        "--gui", "--gui-record", out_dir .. "/no-such-dir/rec.json", dir .. "/rec.lua",
    })
    wait_for("bad record child finishes", function() return proc:State() == "not_running" end, 12000)
    assert(out():find("# --gui-record: save error", 1, true),
        "save error not reported: " .. out())
end

-- 5. --gui quits when the last window closes, --gui-no-auto-quit keeps running
do
    local proc, out, code = spawn({ "--gui", dir .. "/auto_quit.lua" })
    wait_for("auto quit child finishes", function() return proc:State() == "not_running" end, 8000)
    assert(code() == 0, "auto quit exit code: " .. tostring(code()))
    assert(not out():find("auto_quit child timed out", 1, true), "window close did not quit: " .. out())
end
do
    local proc, out, code = spawn({ "--gui-no-auto-quit", dir .. "/no_auto_quit.lua" })
    wait_for("no auto quit child finishes", function() return proc:State() == "not_running" end, 10000)
    assert(code() == 0, "no auto quit exit code: " .. tostring(code()))
    assert(out():find("STILL RUNNING", 1, true),
        "the process should keep running after the window closes: " .. out())
end

log.info("gui_record OK")
shutdown()
