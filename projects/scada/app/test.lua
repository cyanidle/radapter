local M = {}

local ROOT = SCRIPT_DIR:gsub("/app$", "")
local ENTRY = ROOT .. "/scada.lua"

local function golden_path(name)
    return ROOT .. "/goldens/" .. name .. ".json"
end

local function record(name)
    local stdio = STDIO { framing = "slip", protocol = "msgpack" }
    local golden = assert(json_decode(assert(io.open(golden_path(name))):read("*a")))

    local replay_events = {}
    for _, ev in ipairs(golden) do
        if ev.type and ev.type ~= "note" then table.insert(replay_events, ev) end
    end

    local config = require("scada.app.config")
    local qt = QML_Tester()
    qt:record_start()

    local view = QML {
        url = "../qml/Shell.qml",
        properties = {
            persistUi = false,
            home = os.getenv("HOME") or "/",
            qt_version = app_info().qt_version or "5",
            github_url = "https://github.com/cyanidle/radapter",
        },
    }
    qt:wait(1000)
    view { schemas = config.schemas(), pickable = config.pickable(),
        config = { objects = {}, pipes = {},
            visualization = { root = { type = "Column", spacing = 8, children = {} } } } }
    qt:wait(500)

    if #replay_events > 0 then
        local speed = 3.0
        log.info("Replaying {} events at {}x speed...", #replay_events, speed)
        qt:replay_data(json_encode(replay_events), speed)
        qt:wait(1000)
    end

    stdio(qt:record_stop())
    shutdown()
end

function M.run(sub, name)
    if sub == "record" then
        record(assert(name, "usage: scada.lua test record <golden_name>"))
        return
    end
    name = assert(sub, "usage: scada.lua test <golden_name>")

    local golden_file = io.open(golden_path(name), "r")
    assert(golden_file, "golden not found: " .. golden_path(name))
    local golden = assert(json_decode(golden_file:read("*a")))
    golden_file:close()

    local golden_notes = {}
    local golden_events = 0
    for _, ev in ipairs(golden) do
        if ev.type == "note" then table.insert(golden_notes, tostring(ev.data))
        elseif ev.type then golden_events = golden_events + 1 end
    end

    log.info("Golden '{}': {} notes, {} replay events", name, #golden_notes, golden_events)
    if golden_events == 0 then
        log.error("Golden file has no replayable events — did you record with --gui-record?")
        os.exit(1)
    end

    local proc = Process {
        program = app_info().executable,
        arguments = { "--gui", ENTRY, "test", "record", name },
        binary = { framing = "slip", protocol = "msgpack" },
    }

    local done, exit_code, test_events = false, nil, nil
    local stderr_lines = {}

    pipe(proc, function(msg) test_events = msg end)
    pipe(proc.events, function(ev)
        if ev.finished then
            done = true
            exit_code = ev.exit_code or ev.signal
        elseif ev.stderr then
            table.insert(stderr_lines, tostring(ev.stderr))
        end
    end)

    local waited = 0
    local timeout_ms = 120000
    local poll_interval = 500

    local function compare_results()
        if exit_code ~= 0 and exit_code ~= "SIGINT" and exit_code ~= "SIGTERM" then
            log.warn("Recorder exited with {}", exit_code)
            for _, line in ipairs(stderr_lines) do log.warn("  stderr: {}", line) end
        end
        if not test_events then
            log.error("No events received from recorder process")
            os.exit(1)
        end

        local test_notes = {}
        for _, ev in ipairs(test_events) do
            if ev.type == "note" then table.insert(test_notes, tostring(ev.data)) end
        end

        log.info("Test output: {} notes captured", #test_notes)

        local match = true
        local max_n = math.max(#golden_notes, #test_notes)
        if #golden_notes ~= #test_notes then
            log.error("FAIL: note count mismatch: golden={}, test={}", #golden_notes, #test_notes)
            match = false
        end
        for i = 1, max_n do
            local g, t = golden_notes[i], test_notes[i]
            if g == t then
            elseif g == nil then
                log.error("  line {}: unexpected extra note '{}'", i, t)
                match = false
            elseif t == nil then
                log.error("  line {}: missing expected note '{}'", i, g)
                match = false
            else
                log.error("  line {}: expected '{}'", i, g)
                log.error("  line {}:      got '{}'", i, t)
                match = false
            end
        end

        if match then
            log.info("PASS: {} notes match the golden", #golden_notes)
            os.exit(0)
        end
        log.error("FAIL: notes do not match. Update goldens if the changes are intentional:")
        log.error("  --gui --gui-record {} scada.lua config ui-no-persist", golden_path(name))
        os.exit(1)
    end

    local function poll()
        if done then
            compare_results()
        elseif waited >= timeout_ms then
            log.error("Recorder process timed out after {} ms", timeout_ms)
            proc:destroy()
            os.exit(1)
        else
            waited = waited + poll_interval
            after(poll_interval, poll)
        end
    end

    after(0, poll)
end

return M
