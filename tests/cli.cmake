cmake_minimum_required(VERSION 3.16)

# CLI surface checks: --plugin-dirs, --schema (all/filtered), argument and
# config errors, -e/--pre-script/--tags, and the --gui flags in either build.

function(run_radapter out_var err_var rc_var)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env QT_QPA_PLATFORM=offscreen
            "${RADAPTER}" ${ARGN}
        RESULT_VARIABLE rc
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 30)
    set(${out_var} "${out}" PARENT_SCOPE)
    set(${err_var} "${err}" PARENT_SCOPE)
    set(${rc_var} "${rc}" PARENT_SCOPE)
endfunction()

function(expect_ok name)
    run_radapter(out err rc ${ARGN})
    if (NOT rc EQUAL 0)
        message(FATAL_ERROR "${name}: expected exit 0, got ${rc}\n${out}\n${err}")
    endif()
    set(LAST_OUT "${out}" PARENT_SCOPE)
    set(LAST_ERR "${err}" PARENT_SCOPE)
    message(STATUS "PASS: ${name}")
endfunction()

function(expect_fail name pattern)
    run_radapter(out err rc ${ARGN})
    if (rc EQUAL 0)
        message(FATAL_ERROR "${name}: expected a non-zero exit\n${out}\n${err}")
    endif()
    string(FIND "${out}${err}" "${pattern}" found)
    if (found EQUAL -1)
        message(FATAL_ERROR "${name}: missing '${pattern}' in output\n${out}\n${err}")
    endif()
    message(STATUS "PASS: ${name}")
endfunction()

# --plugin-dirs prints the search directories
expect_ok("plugin-dirs" --plugin-dirs)
if ("${LAST_OUT}" STREQUAL "")
    message(FATAL_ERROR "plugin-dirs printed nothing")
endif()

# --definitions prints the Lua API stub embedded at build time
expect_ok("definitions" --definitions)
string(FIND "${LAST_OUT}" "function MqttClient(params)" defs_mqtt)
string(FIND "${LAST_OUT}" "function MqttServer(params)" defs_mqtts)
string(FIND "${LAST_OUT}" "function WebsocketClient(params)" defs_ws)
string(FIND "${LAST_OUT}" "--@class WorkerConfig" defs_cfg)
if (defs_mqtt EQUAL -1 OR defs_mqtts EQUAL -1 OR defs_ws EQUAL -1 OR defs_cfg EQUAL -1)
    message(FATAL_ERROR "definitions output is missing expected API entries")
endif()

# --schema prints every registered schema, or only the named ones
expect_ok("schema-all" --schema)
string(FIND "${LAST_ERR}" "\"ModbusMaster\"" has_master)
string(FIND "${LAST_ERR}" "\"ModbusSlave\"" has_slave)
string(FIND "${LAST_ERR}" "\"Sql\"" has_sql)
if (has_master EQUAL -1 OR has_slave EQUAL -1 OR has_sql EQUAL -1)
    message(FATAL_ERROR "schema-all missed a worker schema: ${LAST_ERR}")
endif()

expect_ok("schema-filter" --schema ModbusMaster)
string(FIND "${LAST_ERR}" "\"ModbusMaster\"" fm)
string(FIND "${LAST_ERR}" "\"ModbusSlave\"" fs)
if (fm EQUAL -1 OR NOT fs EQUAL -1)
    message(FATAL_ERROR "schema-filter mismatch: ${LAST_ERR}")
endif()

expect_ok("schema-two" --schema ModbusSlave Sql)
string(FIND "${LAST_ERR}" "\"ModbusMaster\"" m2)
if (NOT m2 EQUAL -1)
    message(FATAL_ERROR "schema-two leaked an unrequested schema: ${LAST_ERR}")
endif()

# argument errors
expect_fail("unknown-flag" "Unknown argument" --no-such-flag)
expect_fail("bad-debug-port" "--debug-port expects a value in 0..65535" --debug-port 70000)
expect_fail("missing-script" "Error loading file" /nonexistent/radapter_missing.lua)

set(tmp "${CMAKE_CURRENT_BINARY_DIR}/cli-test")
file(MAKE_DIRECTORY "${tmp}")
file(WRITE "${tmp}/bad.lua" "this is not valid lua ~~~\n")
expect_fail("bad-script" "Error loading file" "${tmp}/bad.lua")
expect_fail("raising-script" "boom" -e "error('boom')")

# -e may be repeated; --pre-script runs before the eval expressions
expect_ok("eval-repeat" -e "X = 1" -e "assert(X == 1) shutdown()")
file(WRITE "${tmp}/pre.lua" "PRE = 7\n")
expect_ok("pre-script" --pre-script "${tmp}/pre.lua" -e "assert(PRE == 7) shutdown()")
expect_fail("pre-script-missing" "Error loading file" --pre-script "${tmp}/nope.lua" -e "shutdown()")
expect_ok("tags-flag" --tags -e "assert(type(tags) == 'table') shutdown()")

# --log-level filters like log.set_level and rejects the other names
expect_ok("log-level-error" --log-level E -e "log.info('hidden info line') shutdown()")
string(FIND "${LAST_ERR}" "hidden info line" hfound)
if (NOT hfound EQUAL -1)
    message(FATAL_ERROR "log-level-error leaked an info line: ${LAST_ERR}")
endif()
expect_ok("log-level-debug" --log-level D -e "log.debug('shown debug line') shutdown()")
string(FIND "${LAST_ERR}" "shown debug line" dshown)
if (dshown EQUAL -1)
    message(FATAL_ERROR "log-level-debug dropped a debug line: ${LAST_ERR}")
endif()
expect_fail("bad-log-level" "--log-level expects one of" --log-level nope -e "shutdown()")

# the GUI flags exist in headless builds too and must say why they refuse
if (GUI_BUILD)
    expect_ok("gui-eval" --gui -e "shutdown()")
    expect_ok("gui-no-auto-quit" --gui-no-auto-quit -e "shutdown()")
else()
    expect_fail("gui-headless" "unavailable" --gui -e "shutdown()")
    expect_fail("gui-record-headless" "unavailable" --gui-record "${tmp}/r.json" -e "shutdown()")
    expect_fail("gui-replay-headless" "unavailable" --gui-replay "${tmp}/r.json" -e "shutdown()")
endif()

message(STATUS "cli OK")
