cmake_minimum_required(VERSION 3.16)

# First-fitting GUI plugin loading: a gui plugin whose shared-library dependency
# is missing (copied without libradapter_zz_dep.so, while its name sorts before
# radapter_qt*) is skipped and the next matching plugin loads; --gui-plugin
# selects one by name.

if (NOT DEFINED GUI_PLUGIN OR GUI_PLUGIN STREQUAL "")
    message(STATUS "SKIP: no gui plugin in this build")
    return()
endif()

file(REMOVE_RECURSE "${TEST_DIR}")
file(MAKE_DIRECTORY "${TEST_DIR}/env" "${TEST_DIR}/bin")
set(bad_name "${PREFIX}radapter_zz_bad${SUFFIX}")
configure_file("${BAD_PLUGIN}" "${TEST_DIR}/env/${bad_name}" COPYONLY)

function(run out_var rc_var)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env QT_QPA_PLATFORM=offscreen
            "RADAPTER_PLUGIN_DIRS=${TEST_DIR}/env" "${RADAPTER}" ${ARGN}
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 30)
    set(${out_var} "${out}${err}" PARENT_SCOPE)
    set(${rc_var} "${rc}" PARENT_SCOPE)
endfunction()

# the broken candidate sorts first and is skipped, the real plugin loads
run(out rc --log-level D --gui -e "shutdown()")
if (NOT rc EQUAL 0)
    message(FATAL_ERROR "first-fitting --gui failed (${rc}):\n${out}")
endif()
string(FIND "${out}" "radapter_zz_bad" bad_logged)
if (bad_logged EQUAL -1)
    message(FATAL_ERROR "first-fitting did not try the broken candidate:\n${out}")
endif()
string(FIND "${out}" "${GUI_PLUGIN}" good_logged)
if (good_logged EQUAL -1)
    message(FATAL_ERROR "first-fitting did not load ${GUI_PLUGIN}:\n${out}")
endif()

# --gui-plugin implies --gui and picks the plugin by name
run(out rc --gui-plugin "${GUI_PLUGIN}" -e "shutdown()")
if (NOT rc EQUAL 0)
    message(FATAL_ERROR "--gui-plugin ${GUI_PLUGIN} failed (${rc}):\n${out}")
endif()
run(out rc --gui-plugin no_such_gui_plugin -e "shutdown()")
if (rc EQUAL 0 OR NOT out MATCHES "unavailable")
    message(FATAL_ERROR "--gui-plugin no_such_gui_plugin must fail as unavailable (${rc}):\n${out}")
endif()
run(out rc --gui-plugin radapter_zz_bad -e "shutdown()")
if (rc EQUAL 0 OR NOT out MATCHES "unavailable")
    message(FATAL_ERROR "--gui-plugin of the broken plugin must fail (${rc}):\n${out}")
endif()

# only the broken plugin installed: --gui fails instead of loading nothing
file(COPY "${RADAPTER}" DESTINATION "${TEST_DIR}/bin")
file(COPY "${SDK}" DESTINATION "${TEST_DIR}/bin")
file(COPY "${BAD_PLUGIN}" DESTINATION "${TEST_DIR}/bin")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env QT_QPA_PLATFORM=offscreen
        "${TEST_DIR}/bin/${EXE_NAME}" --gui-plugin radapter_zz_bad -e "shutdown()"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 30)
if (rc EQUAL 0 OR NOT "${out}${err}" MATCHES "unavailable")
    message(FATAL_ERROR "broken-only --gui-plugin must fail as unavailable (${rc}):\n${out}${err}")
endif()

message(STATUS "gui_first_fitting OK")
