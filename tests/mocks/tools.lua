-- Shared helpers for the tests that shell out to external tools.

local tools = {}

-- Returns true when `program` starts and exits with code 0.
function tools.runs(program, ...)
    local proc = Process { program = program, arguments = { ... }, autostart = false }
    local ok = nil
    pipe(proc.events, function(ev)
        if ev.finished then ok = ev.exit_code == 0 end
        if ev.error then ok = false end
    end)
    proc:Start()
    for _ = 1, 150 do
        if ok ~= nil then return ok end
        sleep(20)
    end
    return false
end

local function probe(interp, code)
    return tools.runs(interp, "-c", code)
end

-- Returns a python interpreter that can import nothing but has all `names`
-- (executables found in PATH or in /usr/sbin, /usr/bin), or nil.
function tools.python_with(names)
    local os = require "os"
    local quoted = {}
    for i, n in ipairs(names) do quoted[i] = string.format("%q", n) end
    local code = "import os, shutil, sys\n"
        .. "names = [" .. table.concat(quoted, ", ") .. "]\n"
        .. "ok = all(shutil.which(n) or os.access('/usr/sbin/' + n, os.X_OK)"
        .. " or os.access('/usr/bin/' + n, os.X_OK) for n in names)\n"
        .. "sys.exit(0 if ok else 1)"
    for _, interp in ipairs { os.getenv("PYTHON") or "python3", "python3", "python3.12", "python" } do
        if interp ~= "" and probe(interp, code) then
            return interp
        end
    end
    return nil
end

return tools
