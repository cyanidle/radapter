get_filename_component(RADAPTER_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# The musl core builds no plugins: plugin_solo loads a test plugin built
# against a glibc SDK (RADAPTER_SDK_ONLY=ON in a separate build directory).
set(RADAPTER_TEST_PLUGIN "" CACHE FILEPATH
    "libradapter_test_plugin.so built against a glibc SDK; loaded by the musl build's plugin_solo test")

if (RADAPTER_MUSL)
    if (RADAPTER_TEST_PLUGIN)
        get_filename_component(_test_plugin_dir "${RADAPTER_TEST_PLUGIN}" DIRECTORY)
        add_test(NAME plugin_solo
            COMMAND radapter ${CMAKE_CURRENT_SOURCE_DIR}/plugins/check.lua load
                radapter_test_plugin $<TARGET_FILE_DIR:radapter> ${RADAPTER_TEST_PLUGIN}
            WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
        set_tests_properties(plugin_solo PROPERTIES TIMEOUT 30
            ENVIRONMENT "RADAPTER_PLUGIN_DIRS=${_test_plugin_dir}")
    else()
        message(STATUS "radapter: plugin_solo is not registered; pass "
            "-DRADAPTER_TEST_PLUGIN=<glibc build>/bin/libradapter_test_plugin.so to run it")
    endif()
endif()

if (NOT RADAPTER_STATIC)
    add_test(NAME plugin_search
        COMMAND ${CMAKE_COMMAND}
            -DRADAPTER=$<TARGET_FILE:radapter>
            -DSDK=$<TARGET_FILE:radapter-sdk>
            -DPLUGIN=$<TARGET_FILE:radapter_test_plugin>
            -DBENCH_PLUGIN=$<TARGET_FILE:radapter_bench_plugin>
            -DPREFIX=${CMAKE_SHARED_LIBRARY_PREFIX}
            -DSUFFIX=${CMAKE_SHARED_LIBRARY_SUFFIX}
            -DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/plugin-search-test
            -P ${CMAKE_CURRENT_SOURCE_DIR}/plugins/search.cmake
        WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
    set_tests_properties(plugin_search PROPERTIES TIMEOUT 30)
endif()

if ("test" IN_LIST RADAPTER_STATIC_PLUGINS)
    add_test(NAME plugin_static
        COMMAND radapter ${CMAKE_CURRENT_SOURCE_DIR}/plugins/check.lua load
            radapter_test_plugin $<TARGET_FILE_DIR:radapter> radapter_test_plugin
        WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
    set_tests_properties(plugin_static PROPERTIES TIMEOUT 30)
endif()

add_test(NAME exit_code
    COMMAND ${CMAKE_COMMAND}
        -DRADAPTER=$<TARGET_FILE:radapter>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/exit_code.cmake
    WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
set_tests_properties(exit_code PROPERTIES TIMEOUT 120)

add_test(NAME cli
    COMMAND ${CMAKE_COMMAND}
        -DRADAPTER=$<TARGET_FILE:radapter>
        -DGUI_BUILD=${RADAPTER_GUI_BOOL}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cli.cmake
    WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
set_tests_properties(cli PROPERTIES TIMEOUT 60)

add_test(NAME gui_help
    COMMAND ${CMAKE_COMMAND}
        -DRADAPTER=$<TARGET_FILE:radapter>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/gui_help.cmake
    WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
set_tests_properties(gui_help PROPERTIES TIMEOUT 30)

# A relative QML path resolves against the Lua script file, not the working
# directory (ctest runs these from the build directory).
add_test(NAME qml_relative
    COMMAND radapter ${CMAKE_CURRENT_SOURCE_DIR}/qml_relative/page.lua
    WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
set_tests_properties(qml_relative PROPERTIES TIMEOUT 30)

add_executable(qmlcore_test qmlcore.cpp)
target_link_libraries(qmlcore_test PRIVATE radapter-sdk)
add_test(NAME qmlcore COMMAND qmlcore_test WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
set_tests_properties(qmlcore PROPERTIES TIMEOUT 30)

add_executable(value_test value.cpp)
target_link_libraries(value_test PRIVATE radapter-sdk radapter-lua)
add_test(NAME value COMMAND value_test WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
set_tests_properties(value PROPERTIES TIMEOUT 30)

add_executable(backoff_test backoff.cpp)
target_link_libraries(backoff_test PRIVATE radapter-sdk)
add_test(NAME backoff COMMAND backoff_test WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
set_tests_properties(backoff PROPERTIES TIMEOUT 30)

if (NOT WIN32)
    add_executable(loop_test loop.cpp)
    target_link_libraries(loop_test PRIVATE radapter-sdk)
    add_test(NAME loop COMMAND loop_test WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
    set_tests_properties(loop PROPERTIES TIMEOUT 30)
endif()

file(GLOB RADAPTER_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.lua")
set(_radapter_slow_tests
    redis_mock pq_mock stdio stdio_edge instance_api http_script plugin_meta
    builtins_edge local_edge serial_edge process_edge httpserver_edge http_edge
    websocket_edge mqtt mqtt_server mqtt_server_cli declare qml_model)
# tests built on pseudo-terminals, /bin/sh, POSIX tools and signals
set(_radapter_posix_only_tests
    can_slcan local_edge modbus_rtu serial serial_edge plugin_meta
    process process_edge stdio stdio_edge reload)

set(_qt_qml_env "")
if (RADAPTER_QT_QML_IMPORT_DIR)
    list(APPEND _qt_qml_env "QML2_IMPORT_PATH=${RADAPTER_QT_QML_IMPORT_DIR}")
endif()

foreach(test_file ${RADAPTER_TESTS})
    get_filename_component(test_name ${test_file} NAME_WE)
    set(_skip_test FALSE)
    if(WIN32 AND test_name IN_LIST _radapter_posix_only_tests)
        message(STATUS "Skipping test ${test_name}: it needs a POSIX environment")
        set(_skip_test TRUE)
    elseif(test_name STREQUAL "can" OR test_name STREQUAL "can_cyphal" OR test_name STREQUAL "can_exit")
        if(NOT "virtualcan" IN_LIST RADAPTER_CAN_PLUGINS)
            set(_skip_test TRUE)
        endif()
    elseif(test_name STREQUAL "can_socketcan")
        if(NOT "socketcan" IN_LIST RADAPTER_CAN_PLUGINS)
            set(_skip_test TRUE)
        endif()
    elseif(test_name STREQUAL "can_slcan")
        if(NOT "slcan" IN_LIST RADAPTER_CAN_PLUGINS)
            set(_skip_test TRUE)
        endif()
    elseif(test_name STREQUAL "sql" OR test_name STREQUAL "smoke")
        if(NOT "sqlite" IN_LIST RADAPTER_SQL_PLUGINS)
            set(_skip_test TRUE)
        endif()
    endif()
    if(_skip_test)
        message(STATUS "Skipping test ${test_name}")
        continue()
    endif()
    set(test_argv "")
    set(test_tail "")
    if(test_name STREQUAL "tags")
        list(APPEND test_argv "--tags")
    endif()
    list(APPEND test_argv "${test_file}")
    if(test_name STREQUAL "cli_args")
        # trailing script args: after the file, like on a real command line
        list(APPEND test_tail "alpha" "beta=2" "wheel=fr" "ws://127.0.0.1:9" "x=a=b" "=odd" "1=2")
    endif()
    add_test(
        NAME "${test_name}"
        COMMAND radapter ${test_argv} ${test_tail}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    set_tests_properties("${test_name}" PROPERTIES TIMEOUT 10)
    if(test_name STREQUAL "cli_args")
        # the same contract when the script is introduced by the "--" terminator
        add_test(
            NAME cli_args_dash
            COMMAND radapter -- "${test_file}" ${test_tail}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        )
        set_tests_properties(cli_args_dash PROPERTIES TIMEOUT 10)
    endif()
    if(test_name MATCHES "^can" OR test_name MATCHES "^modbus_"
        OR test_name IN_LIST _radapter_slow_tests)
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 30)
    endif()
    if(test_name STREQUAL "reload" OR test_name STREQUAL "gui_record"
        OR test_name STREQUAL "qml_model")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;${_qt_qml_env}")
    endif()
    if(test_name MATCHES "^modbus_rtu$|^serial$")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 20)
    endif()
endforeach()

add_test(NAME scada_logic
    COMMAND radapter ${RADAPTER_ROOT}/projects/scada/tests/logic.lua
    WORKING_DIRECTORY ${RADAPTER_ROOT})
set_tests_properties(scada_logic PROPERTIES TIMEOUT 30)

if (RADAPTER_GUI_BOOL)
    add_test(NAME scada_editor
        COMMAND radapter --gui ${RADAPTER_ROOT}/projects/scada/tests/editor.lua
        WORKING_DIRECTORY ${RADAPTER_ROOT})
    set_tests_properties(scada_editor PROPERTIES TIMEOUT 120
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;${_qt_qml_env}")
    add_test(NAME scada_hmi
        COMMAND radapter --gui --tags ${RADAPTER_ROOT}/projects/scada/tests/hmi.lua
        WORKING_DIRECTORY ${RADAPTER_ROOT})
    set_tests_properties(scada_hmi PROPERTIES TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;${_qt_qml_env}")
    add_test(NAME scada_ui
        COMMAND radapter --gui ${RADAPTER_ROOT}/projects/scada/tests/ui.lua
        WORKING_DIRECTORY ${RADAPTER_ROOT})
    set_tests_properties(scada_ui PROPERTIES TIMEOUT 120
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;${_qt_qml_env}")
endif()

add_custom_target(scada
    DEPENDS radapter
    COMMAND $<TARGET_FILE:radapter>
            --gui-record ${RADAPTER_ROOT}/qml_record.json
            ${RADAPTER_ROOT}/projects/scada/scada.lua
            config
            ui-no-persist
    WORKING_DIRECTORY ${RADAPTER_ROOT}
    USES_TERMINAL
)

file(GLOB RADAPTER_GOLDENS CONFIGURE_DEPENDS "${RADAPTER_ROOT}/projects/scada/goldens/*.json")

add_custom_target(test_golden_all)

foreach(golden_file ${RADAPTER_GOLDENS})
    get_filename_component(golden_name ${golden_file} NAME_WE)
    add_custom_target(record_golden_${golden_name}
        DEPENDS radapter
        COMMAND
            $<TARGET_FILE:radapter>
            --gui-record ${RADAPTER_ROOT}/projects/scada/goldens/${golden_name}.json
            ${RADAPTER_ROOT}/projects/scada/scada.lua
            config
            ui-no-persist
        WORKING_DIRECTORY "${RADAPTER_ROOT}"
        USES_TERMINAL
    )
    add_custom_target(test_golden_${golden_name}
        DEPENDS radapter
        COMMAND
            $<TARGET_FILE:radapter>
            ${RADAPTER_ROOT}/projects/scada/scada.lua
            test
            ${golden_name}
        WORKING_DIRECTORY "${RADAPTER_ROOT}"
        USES_TERMINAL
    )
    add_dependencies(test_golden_all test_golden_${golden_name})
endforeach()
