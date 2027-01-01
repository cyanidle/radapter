local gui = find_plugin("gui")
if not gui or gui == "" then
    log.info("no gui plugin in this build — skipping qml_model")
    shutdown()
    return
end

local EXE = app_info().executable
local proc = Process { program = EXE, arguments = { "--gui", SCRIPT_DIR .. "/qml_model/child.lua" }, merge_stderr = true }

local buf = ""
local exit_code

pipe(proc, function(m)
    if m.stdout then buf = buf .. m.stdout end
end)

pipe(proc.events, function(ev)
    if ev.finished then exit_code = ev.exit_code end
end)

for _ = 1, 500 do
    if proc:State() == "not_running" then break end
    sleep(20)
end
assert(proc:State() == "not_running", "the qml_model child did not finish: " .. buf)
assert(exit_code == 0, "qml_model child exit code " .. tostring(exit_code) .. ": " .. buf)
assert(buf:find("CHILD OK", 1, true), "qml_model child output: " .. buf)
assert(buf:find("duplicate key", 1, true), "a duplicate key is warned about: " .. buf)
assert(buf:find("arrived after the roles were fixed", 1, true),
    "a field past the first push is warned about: " .. buf)
print("qml_model: ok")
shutdown()
