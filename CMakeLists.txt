cmake_minimum_required(VERSION 3.16)

project(radapter
    LANGUAGES C CXX
    VERSION 3.0
)

include(cmake/get_cpm.cmake)
include(cmake/warnings.cmake)
include(cmake/Versioning.cmake)

set(BUILD_SHARED_LIBS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)

option(RADAPTER_JIT "Use LuaJIT runtime instead of PUC Rio LUA" OFF)
option(RADAPTER_JIT_STATIC "Link LuaJIT statically if JIT is enabled" OFF)
# Default only: a RADAPTER_GUI supplied as a normal variable (toolchain file, embedding
# project, conan toolchain) must win, as it did when this was an option().
if (NOT DEFINED RADAPTER_GUI)
    set(RADAPTER_GUI "AUTO" CACHE STRING
        "GUI capabilities: AUTO (enable when the Qt GUI dev packages are found), ON, OFF")
endif()
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND DEFINED CACHE{RADAPTER_GUI})
    # Advertise AUTO only where it is meaningful: an embedding project may own this cache
    # entry as a plain boolean of its own.
    set_property(CACHE RADAPTER_GUI PROPERTY STRINGS AUTO ON OFF)
endif()
option(RADAPTER_STATIC "Compile SDK as static lib: disables plugins" OFF)
option(RADAPTER_ROS2 "Develop ROS2 plugin" OFF)

if (RADAPTER_JIT_STATIC)
    set(RADAPTER_JIT ON)
endif()

set(RADAPTER_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(RADAPTER_VERSION_MINOR ${PROJECT_VERSION_MINOR})

if (NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()
if (NOT CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core WebSockets Network SerialPort SerialBus Sql)

# Probe the Qt GUI components once, then resolve RADAPTER_GUI to a plain ON/OFF that the
# rest of the build (and Packaging.cmake) sees. Every configure reports the outcome.
set(RADAPTER_GUI_COMPONENTS Gui Qml Quick Widgets)
find_package(Qt6 QUIET COMPONENTS ${RADAPTER_GUI_COMPONENTS})
set(RADAPTER_GUI_FOUND)
set(RADAPTER_GUI_MISSING)
foreach (component IN LISTS RADAPTER_GUI_COMPONENTS)
    if (TARGET Qt6::${component})
        list(APPEND RADAPTER_GUI_FOUND "${component}")
    else()
        list(APPEND RADAPTER_GUI_MISSING "${component}")
    endif()
endforeach()

string(TOUPPER "${RADAPTER_GUI}" RADAPTER_GUI_SETTING)
# AUTO is resolved here, in radapter's own directory scope, so an embedding project that
# inspects RADAPTER_GUI itself (packaging, target selection) still sees the raw "AUTO".
if (RADAPTER_GUI_SETTING STREQUAL "AUTO" AND NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    message(WARNING "RADAPTER_GUI=AUTO is resolved inside radapter and does not propagate "
        "to the embedding project; pass ON or OFF explicitly if it inspects the value.")
endif()
string(REPLACE ";" " " RADAPTER_GUI_FOUND "${RADAPTER_GUI_FOUND}")
if (NOT RADAPTER_GUI_FOUND)
    set(RADAPTER_GUI_FOUND "none")
endif()
string(REPLACE ";" " " RADAPTER_GUI_MISSING "${RADAPTER_GUI_MISSING}")

if (RADAPTER_GUI_SETTING STREQUAL "AUTO")
    if (RADAPTER_GUI_MISSING)
        set(RADAPTER_GUI OFF)
    else()
        set(RADAPTER_GUI ON)
    endif()
elseif (RADAPTER_GUI)
    if (RADAPTER_GUI_MISSING)
        message(FATAL_ERROR "RADAPTER_GUI=${RADAPTER_GUI_SETTING} requires the Qt GUI "
            "development packages, but these components were not found: ${RADAPTER_GUI_MISSING}. "
            "Install qt6-base-dev and qt6-declarative-dev, or use RADAPTER_GUI=AUTO/OFF.")
    endif()
    set(RADAPTER_GUI ON)
else()
    set(RADAPTER_GUI OFF)
endif()

set(RADAPTER_GUI_REPORT "radapter: RADAPTER_GUI=${RADAPTER_GUI_SETTING} -> ")
if (RADAPTER_GUI)
    string(APPEND RADAPTER_GUI_REPORT "GUI build")
else()
    string(APPEND RADAPTER_GUI_REPORT "headless build")
endif()
string(APPEND RADAPTER_GUI_REPORT " (Qt GUI components found: ${RADAPTER_GUI_FOUND}")
if (RADAPTER_GUI_MISSING)
    string(APPEND RADAPTER_GUI_REPORT ", missing: ${RADAPTER_GUI_MISSING}")
endif()
string(APPEND RADAPTER_GUI_REPORT ")")
message(STATUS "${RADAPTER_GUI_REPORT}")

add_subdirectory(deps)
include(cmake/Deps.cmake)

set(CMAKE_AUTOMOC ON)

add_library(qctrl STATIC deps/qctrlsignals/qctrlsignalhandler.cpp)
target_include_directories(qctrl PUBLIC deps/qctrlsignals)
if (UNIX)
    target_sources(qctrl PRIVATE deps/qctrlsignals/qctrlsignalhandler_unix.cpp)
elseif(WIN32)
    target_sources(qctrl PRIVATE deps/qctrlsignals/qctrlsignalhandler_win.cpp)
endif()
target_link_libraries(qctrl PRIVATE Qt6::Core)
target_compile_definitions(qctrl PUBLIC Q_CTRL_SIGNALS_EXPORT=)

get_build_identity(RADAPTER)
configure_file(cmake/radapter_info.hpp.in ${CMAKE_BINARY_DIR}/_info/radapter_info.hpp)

file(GLOB_RECURSE RADAPTER_SRC CONFIGURE_DEPENDS src/*.cpp)
file(GLOB_RECURSE RADAPTER_HEADERS CONFIGURE_DEPENDS src/*.h src/*.hpp include/*.hpp)

if (NOT RADAPTER_GUI)
    list(FILTER RADAPTER_SRC EXCLUDE REGEX src/workers/gui/)
    list(FILTER RADAPTER_HEADERS EXCLUDE REGEX src/workers/gui/)
endif()

file(GLOB_RECURSE RADAPTER_SCRIPTS CONFIGURE_DEPENDS src/scripts/*.lua)

function(radapter_scripts)
    set(scripts_dir ${CMAKE_CURRENT_BINARY_DIR}/_scripts)
    set(scripts_qrc ${scripts_dir}/radapter.qrc)
    set(prepared_scripts)
    set(qrc_content "<RCC>\n<qresource prefix=\"/scripts\">\n")

    foreach(file ${ARGN})
        get_filename_component(name ${file} NAME)
        message(STATUS "Embedding file => scripts/${name}")
        set(out ${scripts_dir}/${name})
        list(APPEND prepared_scripts ${out})
        if (RADAPTER_JIT OR CMAKE_CROSSCOMPILING) #no precompile for JIT or Cross
            add_custom_command(
                OUTPUT ${out}
                DEPENDS ${file}
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${file} ${out}
                COMMENT "Copy => ${out}"
            )
        else()
            add_custom_command(
                OUTPUT ${out}
                DEPENDS radapter-luac ${file}
                COMMAND $<TARGET_FILE:radapter-luac>
                ARGS -o ${out} ${file}
                COMMENT "Precompiling => ${out}"
            )
        endif()
        string(APPEND qrc_content "<file>${name}</file>\n")
    endforeach()

    add_custom_target(embedded_scripts DEPENDS ${prepared_scripts})

    string(APPEND qrc_content "</qresource>\n</RCC>\n")

    file(GENERATE OUTPUT ${scripts_qrc} CONTENT ${qrc_content})

    qt_add_resources(RADAPTER_QRC ${scripts_qrc}
        OPTIONS --compress 9 --threshold 70
    )
    # rcc's configure-time qrc scan can't see the precompiled scripts (they are
    # generated later), so without this a script edit needs a clean rebuild
    add_custom_command(OUTPUT ${RADAPTER_QRC} APPEND DEPENDS ${prepared_scripts})
    set(RADAPTER_QRC ${RADAPTER_QRC} PARENT_SCOPE)
endfunction()

radapter_scripts(${RADAPTER_SCRIPTS})

set(RADAPTER_ALL_SRC ${RADAPTER_SRC} ${RADAPTER_TOPLEVEL_SRC} ${RADAPTER_HEADERS} ${RADAPTER_QRC})

# qmlcore keeps its JS runtime (and, later, page assets) in Qt resources, so the
# engine serves/loads them without any file on disk
qt_add_resources(RADAPTER_QMLCORE_QRC src/qmlcore/qmlcore.qrc)
set(RADAPTER_ALL_SRC ${RADAPTER_ALL_SRC} ${RADAPTER_QMLCORE_QRC})

if (RADAPTER_STATIC)
    add_library(radapter-sdk STATIC ${RADAPTER_ALL_SRC})
else()
    add_library(radapter-sdk SHARED ${RADAPTER_ALL_SRC})
endif()
set_target_warnings(radapter-sdk PRIVATE OFF)
target_compile_definitions(radapter-sdk PRIVATE RADAPTER_API=Q_DECL_EXPORT)
target_compile_definitions(radapter-sdk INTERFACE RADAPTER_API=Q_DECL_IMPORT)
target_include_directories(radapter-sdk PUBLIC include ${CMAKE_BINARY_DIR}/_info)
target_include_directories(radapter-sdk PRIVATE src)
target_link_system_libraries(radapter-sdk PRIVATE hiredis hiredis_ssl)
add_dependencies(radapter-sdk embedded_scripts)

if (MSVC)
    target_compile_options(radapter-sdk PRIVATE /Zc:__cplusplus)
elseif(CMAKE_CXX_COMPILER_ID MATCHES ".*Clang")
    target_compile_options(radapter-sdk PRIVATE -Wno-old-style-cast -Wno-nested-anon-types)
else()
    target_compile_options(radapter-sdk PRIVATE -Wno-old-style-cast -Wno-stringop-overflow)
endif()

add_library(radapter-qt INTERFACE)

target_link_libraries(radapter-qt INTERFACE
    Qt6::Core Qt6::SerialPort Qt6::SerialBus
    Qt6::Sql Qt6::WebSockets Qt6::Network
    llhttp
)
if (RADAPTER_GUI)
    target_link_libraries(radapter-qt INTERFACE Qt6::Gui Qt6::Qml Qt6::Quick Qt6::Widgets)
endif()

target_link_libraries(radapter-sdk PUBLIC
    radapter-qt
    radapter::uv
    rpcxx-future
    glua
    radapter-lua
    describe
    fmt
    libcxxcanard)

target_link_libraries(radapter-sdk PRIVATE
    rpcxx-json
    radapter-luafs
    radapter-luasock
    radapter::zlib
    radapter::curl
    radapter::websockets
    radapter::sqlite3
    radapter::pq
    radapter::lightmodbus
    radapter::url
    Boost::coroutine2)

if (CMAKE_BUILD_TYPE MATCHES "Debug")
    target_compile_definitions(radapter-sdk PUBLIC QT_QML_DEBUG)
endif()

install(TARGETS radapter-sdk EXPORT radapter-config COMPONENT radapter_runtime)
# Component-install is on, so the SDK headers must be named explicitly or they
# land in Unspecified and are dropped from the engine DEB.
install(DIRECTORY include/radapter DESTINATION include COMPONENT radapter_runtime)
install(FILES ${CMAKE_BINARY_DIR}/_info/radapter_info.hpp DESTINATION include/radapter
    COMPONENT radapter_runtime)

function(create_radapter_plugin name)
    set(options)
    set(args)
    set(multi_args FILES)
    cmake_parse_arguments(PARSE_ARGV 0 ARG "${options}" "${args}" "${multi_args}")

    add_library(${name} SHARED ${ARG_FILES})
    target_link_libraries(${name} PUBLIC radapter-sdk)
endfunction()

if (NOT RADAPTER_SDK_ONLY)
    add_executable(radapter ./app/main.cpp)
    target_link_libraries(radapter PRIVATE
        qctrl
        argparse
        efsw-static
        radapter-sdk)
    install(TARGETS radapter EXPORT radapter-config COMPONENT radapter_runtime)

    create_radapter_plugin(radapter_test_plugin
        FILES plugins/test.cpp
    )

    create_radapter_plugin(radapter_bench_plugin
        FILES bench/bench_plugin.cpp
    )

    add_custom_target(bench
        COMMAND $<TARGET_FILE:radapter> ${CMAKE_CURRENT_SOURCE_DIR}/bench/run_all.lua
        DEPENDS radapter radapter_bench_plugin
        USES_TERMINAL)
endif()

if (RADAPTER_ROS2)
    add_subdirectory(plugins/ros)
endif()


enable_testing()

if (NOT RADAPTER_SDK_ONLY AND NOT RADAPTER_STATIC)
    add_test(NAME plugin_search
        COMMAND ${CMAKE_COMMAND}
            -DRADAPTER=$<TARGET_FILE:radapter>
            -DSDK=$<TARGET_FILE:radapter-sdk>
            -DPLUGIN=$<TARGET_FILE:radapter_test_plugin>
            -DPREFIX=${CMAKE_SHARED_LIBRARY_PREFIX}
            -DSUFFIX=${CMAKE_SHARED_LIBRARY_SUFFIX}
            -DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/plugin-search-test
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/search.cmake)
    set_tests_properties(plugin_search PROPERTIES TIMEOUT 30)
endif()

if (NOT RADAPTER_SDK_ONLY)
    add_test(NAME exit_code
        COMMAND ${CMAKE_COMMAND}
            -DRADAPTER=$<TARGET_FILE:radapter>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/exit_code.cmake)
    set_tests_properties(exit_code PROPERTIES TIMEOUT 120)
endif()

add_executable(qmlcore_test tests/qmlcore.cpp)
target_link_libraries(qmlcore_test PRIVATE radapter-sdk)
add_test(NAME qmlcore COMMAND qmlcore_test)
set_tests_properties(qmlcore PROPERTIES TIMEOUT 30)

add_executable(value_test tests/value.cpp)
target_link_libraries(value_test PRIVATE radapter-sdk)
add_test(NAME value COMMAND value_test)
set_tests_properties(value PROPERTIES TIMEOUT 30)

if (NOT WIN32)
    add_executable(loop_test tests/loop.cpp)
    target_link_libraries(loop_test PRIVATE radapter-sdk)
    add_test(NAME loop COMMAND loop_test)
    set_tests_properties(loop PROPERTIES TIMEOUT 30)
endif()

file(GLOB RADAPTER_TESTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.lua")

foreach(test_file ${RADAPTER_TESTS})
    get_filename_component(test_name ${test_file} NAME_WE)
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
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    set_tests_properties("${test_name}" PROPERTIES TIMEOUT 10)
    if(test_name MATCHES "^can")
        # Qt's virtualcan bus is machine-wide, so these tests must not run concurrently
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 30 RESOURCE_LOCK can_virtual_bus)
    endif()
    if(test_name MATCHES "^modbus_rtu$|^serial$")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 20)
    endif()
endforeach()


if (NOT RADAPTER_SDK_ONLY)
    add_custom_target(scada
        DEPENDS radapter
        COMMAND $<TARGET_FILE:radapter>
                --gui-record ${CMAKE_CURRENT_SOURCE_DIR}/qml_record.json
                ${CMAKE_CURRENT_SOURCE_DIR}/projects/scada/scada.lua
                config
                ui-no-persist
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        USES_TERMINAL
    )

    file(GLOB RADAPTER_GOLDENS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/projects/scada/goldens/*.json")

    add_custom_target(test_golden_all)

    foreach(golden_file ${RADAPTER_GOLDENS})
        get_filename_component(golden_name ${golden_file} NAME_WE)
        add_custom_target(record_golden_${golden_name}
            DEPENDS radapter
            COMMAND
                $<TARGET_FILE:radapter>
                --gui-record ${CMAKE_CURRENT_SOURCE_DIR}/projects/scada/goldens/${golden_name}.json
                ${CMAKE_CURRENT_SOURCE_DIR}/projects/scada/scada.lua
                config
                ui-no-persist
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            USES_TERMINAL
        )
        add_custom_target(test_golden_${golden_name}
            DEPENDS radapter
            COMMAND
                $<TARGET_FILE:radapter>
                ${CMAKE_CURRENT_SOURCE_DIR}/projects/scada/scada.lua
                test
                ${golden_name}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            USES_TERMINAL
        )
        add_dependencies(test_golden_all test_golden_${golden_name})
    endforeach()
endif()

if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(cmake/Packaging.cmake)
endif()
