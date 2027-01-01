local tools = require "mocks.tools"
if not tools.runs("node", "--version") then
    log.info("qmlcore_runtime SKIPPED (node is not installed)")
    shutdown()
    return
end

local runtime = SCRIPT_DIR .. "/../src/qmlcore/runtime.js"
local proc = Process { program = "node", arguments = { SCRIPT_DIR .. "/qmlcore/defaults.js", runtime }, merge_stderr = true }

local buf = ""
local exit_code

pipe(proc, function(m)
    if m.stdout then buf = buf .. m.stdout end
end)

pipe(proc.events, function(ev)
    if ev.finished then exit_code = ev.exit_code end
end)

for _ = 1, 250 do
    if proc:State() == "not_running" then break end
    sleep(20)
end
assert(proc:State() == "not_running", "the node child did not finish: " .. buf)
assert(exit_code == 0, "node child exit code " .. tostring(exit_code) .. ": " .. buf)
assert(buf:find("runtime defaults OK", 1, true), "node child output: " .. buf)
print("qmlcore_runtime: ok")
shutdown()
