cmake_minimum_required(VERSION 3.16)

file(REMOVE_RECURSE "${TEST_DIR}")
file(MAKE_DIRECTORY "${TEST_DIR}/bin/plugins" "${TEST_DIR}/cwd"
    "${TEST_DIR}/env" "${TEST_DIR}/configured" "${TEST_DIR}/system")
file(COPY "${RADAPTER}" "${SDK}" DESTINATION "${TEST_DIR}/bin")
if (WIN32)
    # the SDK links the JIT runtime as a separate dll next to the executable
    get_filename_component(radapter_dir "${RADAPTER}" DIRECTORY)
    file(GLOB runtime_dlls "${radapter_dir}/lua*.dll")
    if (runtime_dlls)
        file(COPY ${runtime_dlls} DESTINATION "${TEST_DIR}/bin")
    endif()
endif()
file(COPY "${CMAKE_CURRENT_LIST_DIR}/check.lua" DESTINATION "${TEST_DIR}/cwd")
get_filename_component(exe_name "${RADAPTER}" NAME)
set(exe "${TEST_DIR}/bin/${exe_name}")
set(script "${TEST_DIR}/cwd/check.lua")
set(env_path "${TEST_DIR}/env")

function(copy_plugin dir name)
    configure_file("${PLUGIN}" "${dir}/${PREFIX}${name}${SUFFIX}" COPYONLY)
endfunction()

function(check_env env1 env2 mode name resolved)
    if (env1 STREQUAL "")
        set(env1 "RADAPTER_PLUGIN_TEST=1")
    endif()
    if (env2 STREQUAL "")
        set(env2 "RADAPTER_PLUGIN_TEST=1")
    endif()
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E env "RADAPTER_PLUGIN_DIRS=${env_path}" "${env1}" "${env2}"
            ${sandbox} "${exe}" "${script}" "${mode}" "${name}"
            "${TEST_DIR}/bin" "${resolved}"
        WORKING_DIRECTORY "${TEST_DIR}/cwd"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 5)
    if (NOT result STREQUAL "0" OR NOT out MATCHES "plugin-search check OK")
        message(FATAL_ERROR "${mode} ${name}: ${result}\n${out}\n${err}")
    endif()
    message(STATUS "PASS: ${mode} ${name}")
endfunction()

function(check mode name resolved)
    check_env("" "" "${mode}" "${name}" "${resolved}")
endfunction()

copy_plugin("${TEST_DIR}/bin" "search_beside")
copy_plugin("${TEST_DIR}/bin/plugins" "search_subdir")
copy_plugin("${TEST_DIR}/env" "search_env")
copy_plugin("${TEST_DIR}/configured" "search_configured")

check(load search_beside "${TEST_DIR}/bin/${PREFIX}search_beside${SUFFIX}")
check(load search_subdir "${TEST_DIR}/bin/plugins/${PREFIX}search_subdir${SUFFIX}")
check(load "${PREFIX}search_subdir${SUFFIX}" "${TEST_DIR}/bin/plugins/${PREFIX}search_subdir${SUFFIX}")
check(load search_env "${TEST_DIR}/env/${PREFIX}search_env${SUFFIX}")
check(load "${TEST_DIR}/bin/plugins/search_subdir"
    "${TEST_DIR}/bin/plugins/${PREFIX}search_subdir${SUFFIX}")
check(load "../bin/plugins/search_subdir"
    "${TEST_DIR}/bin/plugins/${PREFIX}search_subdir${SUFFIX}")
check(load "../bin/plugins/${PREFIX}search_subdir${SUFFIX}"
    "${TEST_DIR}/bin/plugins/${PREFIX}search_subdir${SUFFIX}")

configure_file("${BENCH_PLUGIN}" "${TEST_DIR}/env/${PREFIX}meta_renamed${SUFFIX}" COPYONLY)
check(meta radapter_bench_plugin "")

check(missing radapter_plugin_search_missing "")
check(explicit_missing "./search_subdir" "")
check(explicit_missing "absent/search_subdir" "")
check(explicit_missing "${TEST_DIR}/cwd/search_subdir" "")

# A real library that is not a radapter plugin must be reported as such.
configure_file("${SDK}" "${TEST_DIR}/bin/plugins/${PREFIX}search_invalid${SUFFIX}" COPYONLY)
check(invalid search_invalid "")

# RADAPTER_PLUGIN_DIR and RADAPTER_PLUGIN_DIRS win over the fallback directories;
# DIR (single) wins over DIRS, whose entries are tried in order.
copy_plugin("${TEST_DIR}/bin/plugins" "search_env")
copy_plugin("${TEST_DIR}/bin/plugins" "search_configured")
copy_plugin("${TEST_DIR}/configured" "search_env")
check_env("RADAPTER_PLUGIN_DIR=${TEST_DIR}/configured" "" load search_configured
    "${TEST_DIR}/configured/${PREFIX}search_configured${SUFFIX}")
check_env("RADAPTER_PLUGIN_DIR=${TEST_DIR}/configured"
    "RADAPTER_PLUGIN_DIRS=${TEST_DIR}/env" load search_env
    "${TEST_DIR}/configured/${PREFIX}search_env${SUFFIX}")
check_env("RADAPTER_PLUGIN_DIRS=${TEST_DIR}/configured;${TEST_DIR}/env" "" load search_env
    "${TEST_DIR}/configured/${PREFIX}search_env${SUFFIX}")

# Exercise the literal system path in a private mount namespace, never /usr on
# the host. Other platforms and restricted CI still run all tests above.
find_program(BWRAP bwrap)
if (BWRAP)
    execute_process(COMMAND "${BWRAP}" --ro-bind / / -- true
        RESULT_VARIABLE sandbox_result OUTPUT_QUIET ERROR_QUIET TIMEOUT 5)
endif()
if (BWRAP AND sandbox_result STREQUAL "0")
    copy_plugin("${TEST_DIR}/system" "search_system")
    set(sandbox "${BWRAP}" --ro-bind / / --tmpfs /usr/lib)
    file(GLOB system_libs "/usr/lib/*")
    foreach(lib ${system_libs})
        if (NOT lib STREQUAL "/usr/lib/radapter")
            list(APPEND sandbox --ro-bind "${lib}" "${lib}")
        endif()
    endforeach()
    list(APPEND sandbox --ro-bind "${TEST_DIR}/system" /usr/lib/radapter/plugins --)
    check(load search_system "/usr/lib/radapter/plugins/${PREFIX}search_system${SUFFIX}")
    check(load "${PREFIX}search_system${SUFFIX}"
        "/usr/lib/radapter/plugins/${PREFIX}search_system${SUFFIX}")
    # a local plugin wins over the system-wide one of the same name
    copy_plugin("${TEST_DIR}/bin" "search_system")
    check(load search_system "${TEST_DIR}/bin/${PREFIX}search_system${SUFFIX}")
    check(load "${PREFIX}search_system${SUFFIX}"
        "${TEST_DIR}/bin/${PREFIX}search_system${SUFFIX}")
else()
    message(STATUS "SKIP: system-path loading requires working bubblewrap")
endif()
