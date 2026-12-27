cmake_minimum_required(VERSION 3.16)

project(radapter
    LANGUAGES C CXX ASM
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
set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)

option(RADAPTER_STATIC "Compile SDK as static lib: disables plugins" OFF)
option(RADAPTER_SDK_ONLY "Build only radapter-sdk (embedding / plugin development)" OFF)
option(RADAPTER_ROS2 "Build the ROS2 plugin" OFF)
option(RADAPTER_PQ "Build the libpq SQL plugin (a separate runtime plugin)" ON)
option(RADAPTER_PREFER_SYSTEM_LIBS
    "Use installed system libraries when found; a CPM fetch is the fallback (libpq and LuaJIT are always system)" ON)
option(RADAPTER_JIT "Use LuaJIT runtime instead of PUC Rio LUA" OFF)
option(RADAPTER_JIT_STATIC "Link LuaJIT statically if JIT is enabled" OFF)
option(RADAPTER_MUSL "Target musl libc built from source; fully static binary with static libc++ (Clang only)" OFF)
option(RADAPTER_PLUGINS_WITH_SOLO
    "Load plugins through the solo ELF loader (requires RADAPTER_MUSL)" OFF)
option(RADAPTER_MIMALLOC "Use mimalloc as the allocator" OFF)
set(RADAPTER_PLUGIN_ONLY "" CACHE STRING "Build only the listed plugins against the SDK headers (semicolon list: pq, ros); skips the SDK library, executable and tests")

# A static executable that loads plugins through solo exports its static
# symbol table to the loader: with hidden visibility lld turns those symbols
# local and solo cannot resolve deps (fmt, libc++, ...) from the plugin.
if (RADAPTER_MUSL AND RADAPTER_PLUGINS_WITH_SOLO)
    set(CMAKE_VISIBILITY_INLINES_HIDDEN OFF)
    set(CMAKE_C_VISIBILITY_PRESET default)
    set(CMAKE_CXX_VISIBILITY_PRESET default)
else()
    set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
    set(CMAKE_C_VISIBILITY_PRESET hidden)
    set(CMAKE_CXX_VISIBILITY_PRESET hidden)
endif()

# Builtin backend plugins are linked into radapter-sdk; excluded plugins are not
# compiled and their dependencies are not required.
set(RADAPTER_SQL_PLUGINS "sqlite" CACHE STRING
    "Builtin SQL backend plugins to include (semicolon list; empty for none)")
set(RADAPTER_CAN_PLUGINS "virtualcan;socketcan" CACHE STRING
    "Builtin CAN backend plugins to include (semicolon list; empty for none)")

# libpq is a system glibc library, so it can only be a runtime plugin of the
# glibc/SDK build: static and musl builds never load it.
set(RADAPTER_BUILD_PQ ${RADAPTER_PQ})
if (RADAPTER_STATIC OR RADAPTER_MUSL OR RADAPTER_SDK_ONLY)
    set(RADAPTER_BUILD_PQ OFF)
endif()

set(RADAPTER_PLUGIN_SRC)
set(RADAPTER_BUILTIN_PLUGIN_NAMES)
foreach(kind sql can)
    string(TOUPPER ${kind} KIND)
    file(GLOB _available CONFIGURE_DEPENDS LIST_DIRECTORIES true
        RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/${kind}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/${kind}/*")
    list(SORT _available)
    foreach(name IN LISTS RADAPTER_${KIND}_PLUGINS)
        if (NOT name MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
            message(FATAL_ERROR "RADAPTER_${KIND}_PLUGINS: invalid plugin name '${name}'")
        endif()
        if (NOT name IN_LIST _available)
            message(FATAL_ERROR "RADAPTER_${KIND}_PLUGINS: unknown ${kind} plugin '${name}' (available: ${_available})")
        endif()
        if (name IN_LIST RADAPTER_BUILTIN_PLUGIN_NAMES)
            message(FATAL_ERROR "Builtin plugin '${name}' is selected more than once; plugin names must be unique across RADAPTER_SQL_PLUGINS and RADAPTER_CAN_PLUGINS")
        endif()
        list(APPEND RADAPTER_BUILTIN_PLUGIN_NAMES "${name}")
        file(GLOB _plugin_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/${kind}/${name}/*.cpp")
        list(APPEND RADAPTER_PLUGIN_SRC ${_plugin_srcs})
    endforeach()
endforeach()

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

include(deps/StaticRuntime.cmake)
if (NOT RADAPTER_PLUGIN_ONLY)
    radapter_setup_static_runtime()
    list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/deps)
    include(deps/Ssl.cmake)
endif()

if (NOT RADAPTER_PLUGIN_ONLY)
# Probe the Qt GUI components once, then resolve RADAPTER_GUI to a plain ON/OFF that the
# rest of the build sees. Every configure reports the outcome.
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
    elseif (RADAPTER_MUSL AND NOT RADAPTER_PLUGINS_WITH_SOLO)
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

# Qt is linked only into the GUI build; the headless build has no Qt at all.
if (RADAPTER_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick Widgets)
    set(CMAKE_AUTOMOC ON)
endif()
else()
    set(RADAPTER_GUI OFF)
endif()

add_subdirectory(deps)

get_build_identity(RADAPTER)
if (RADAPTER_GUI)
    set(RADAPTER_GUI_BOOL 1)
else()
    set(RADAPTER_GUI_BOOL 0)
endif()
configure_file(cmake/radapter_info.hpp.in ${CMAKE_BINARY_DIR}/_info/radapter_info.hpp)

if (RADAPTER_PLUGIN_ONLY)
    # Plugin-only build: the SDK headers are enough to compile the plugins; their
    # SDK symbols are resolved from the executable at load time (solo), so no SDK
    # library is built and only the header dependencies are fetched.
    set(RADAPTER_PLUGIN_INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_BINARY_DIR}/_info
        ${RADAPTER_PLUGIN_LUA_INCLUDES})
    foreach(_dep_target fmt describe glua rpcxx-json)
        radapter_usage_include_dirs(${_dep_target} _dep_inc)
        list(APPEND RADAPTER_PLUGIN_INCLUDES ${_dep_inc})
    endforeach()
    list(REMOVE_DUPLICATES RADAPTER_PLUGIN_INCLUDES)

    if (NOT TARGET radapter_plugin_provider)
        set(stub_src "${CMAKE_BINARY_DIR}/_info/radapter_provider_stub.c")
        file(WRITE "${stub_src}" "int radapter_provider_anchor = 0;\n")
        add_library(radapter_plugin_provider SHARED "${stub_src}")
        set_target_properties(radapter_plugin_provider PROPERTIES OUTPUT_NAME radapter-sdk)
        target_link_options(radapter_plugin_provider PRIVATE -nostdlib)
    endif()

    function(create_radapter_plugin name)
        set(options)
        set(args)
        set(multi_args FILES)
        cmake_parse_arguments(PARSE_ARGV 0 ARG "${options}" "${args}" "${multi_args}")
        add_library(${name} SHARED ${ARG_FILES})
        # a glibc plugin is a plain DSO linked without libc/libc++/crt: the SDK,
        # C++ runtime and libc symbols resolve from the executable through solo
        set(crt_src "${CMAKE_BINARY_DIR}/_info/radapter_plugin_crt.c")
        file(WRITE "${crt_src}" "void* __dso_handle = &__dso_handle;\n")
        target_sources(${name} PRIVATE "${crt_src}")
        target_include_directories(${name} SYSTEM PRIVATE ${RADAPTER_PLUGIN_INCLUDES})
        target_include_directories(${name} PRIVATE ${RADAPTER_PLUGIN_INCLUDES})
        target_link_options(${name} PRIVATE -nostdlib -Wl,--no-as-needed)
        target_link_libraries(${name} PRIVATE radapter_plugin_provider)
    endfunction()

    if ("pq" IN_LIST RADAPTER_PLUGIN_ONLY)
        add_subdirectory(plugins/pq)
    endif()
    if ("ros" IN_LIST RADAPTER_PLUGIN_ONLY)
        add_subdirectory(plugins/ros)
    endif()
    return()
endif()

set(_plugin_decls)
set(_plugin_entries)
foreach(name IN LISTS RADAPTER_BUILTIN_PLUGIN_NAMES)
    string(APPEND _plugin_decls "void radapter_builtin_plugin_${name}(radapter::Instance*, radapter::vector<radapter::Value> const&);\n")
    string(APPEND _plugin_entries "    {\"${name}\", radapter_builtin_plugin_${name}},\n")
endforeach()
if (RADAPTER_BUILTIN_PLUGIN_NAMES)
    set(_plugin_table "static Entry const table[] = {\n${_plugin_entries}};\nEntry const* selected = table;\nsize_t const selectedCount = sizeof(table) / sizeof(table[0]);\n")
else()
    set(_plugin_table "Entry const* selected = nullptr;\nsize_t const selectedCount = 0;\n")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/_info/builtin_plugins.cpp"
"#include \"builtin.hpp\"

${_plugin_decls}
namespace radapter::builtin::plugins {
${_plugin_table}}
")

file(GLOB_RECURSE RADAPTER_SRC CONFIGURE_DEPENDS src/*.cpp)
file(GLOB_RECURSE RADAPTER_HEADERS CONFIGURE_DEPENDS src/*.h src/*.hpp include/*.hpp)
list(FILTER RADAPTER_SRC EXCLUDE REGEX src/plugins/)
list(APPEND RADAPTER_SRC "${CMAKE_BINARY_DIR}/_info/builtin_plugins.cpp" ${RADAPTER_PLUGIN_SRC})

file(GLOB_RECURSE RADAPTER_SCRIPTS CONFIGURE_DEPENDS src/scripts/*.lua)

# Embedded resources: the Lua scripts (precompiled by radapter-luac) and the
# qmlcore JS runtime go into one zstd-compressed bundle, linked in as a `.S`
# incbin (Unix) or an RCDATA resource (Windows) — no Qt resource system.
set(scripts_dir ${CMAKE_CURRENT_BINARY_DIR}/_scripts)
set(embed_inputs)
set(embed_deps)

foreach(file ${RADAPTER_SCRIPTS})
    get_filename_component(name ${file} NAME)
    message(STATUS "Embedding file => scripts/${name}")
    set(out ${scripts_dir}/${name})
    list(APPEND embed_inputs "scripts/${name}=${out}")
    list(APPEND embed_deps ${out})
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
endforeach()

list(APPEND embed_inputs "qmlcore/runtime.js=${CMAKE_CURRENT_SOURCE_DIR}/src/qmlcore/runtime.js")
list(APPEND embed_deps "${CMAKE_CURRENT_SOURCE_DIR}/src/qmlcore/runtime.js")

if (CMAKE_CROSSCOMPILING)
    if (NOT RADAPTER_EMBED_TOOL)
        message(FATAL_ERROR "Cross-compiling: pass -DRADAPTER_EMBED_TOOL=<path to a "
            "host-built radapter-embed> (tools/embed/main.cpp, built for the host)")
    endif()
    set(radapter_embed_cmd ${RADAPTER_EMBED_TOOL})
    list(APPEND embed_deps ${RADAPTER_EMBED_TOOL})
else()
    add_executable(radapter-embed EXCLUDE_FROM_ALL tools/embed/main.cpp)
    target_link_libraries(radapter-embed PRIVATE radapter::zstd)
    if (RADAPTER_MUSL)
        target_link_libraries(radapter-embed PRIVATE ${RADAPTER_LIBCXX_LIBRARIES} m dl)
    endif()
    set(radapter_embed_cmd $<TARGET_FILE:radapter-embed>)
    list(APPEND embed_deps radapter-embed)
endif()

set(embed_dir ${CMAKE_CURRENT_BINARY_DIR}/_embed)
file(MAKE_DIRECTORY ${embed_dir})
set(embed_blob ${embed_dir}/radapter_embed.bin)
if (WIN32)
    enable_language(RC)
    set(embed_stub ${embed_dir}/radapter_embed.rc)
    set(embed_format rc)
else()
    set(embed_stub ${embed_dir}/radapter_embed.S)
    set(embed_format asm)
endif()

add_custom_command(
    OUTPUT ${embed_blob} ${embed_stub}
    COMMAND ${radapter_embed_cmd} ${embed_format} ${embed_stub} ${embed_blob} ${embed_inputs}
    DEPENDS ${embed_deps}
    COMMENT "Bundling embedded resources"
    VERBATIM
)

set(RADAPTER_ALL_SRC ${RADAPTER_SRC} ${RADAPTER_TOPLEVEL_SRC} ${RADAPTER_HEADERS} ${embed_stub})

if (RADAPTER_STATIC)
    add_library(radapter-sdk STATIC ${RADAPTER_ALL_SRC})
else()
    add_library(radapter-sdk SHARED ${RADAPTER_ALL_SRC})
endif()
set_target_warnings(radapter-sdk PRIVATE OFF)
target_compile_definitions(radapter-sdk PRIVATE RADAPTER_BUILDING)
target_include_directories(radapter-sdk PUBLIC include ${CMAKE_BINARY_DIR}/_info)
target_include_directories(radapter-sdk PRIVATE src)
target_include_directories(radapter-sdk SYSTEM PRIVATE ${RADAPTER_BOOST_INCLUDE_DIRS})
target_link_system_libraries(radapter-sdk PRIVATE hiredis hiredis_ssl)

# The fetched AWS-LC is static and exports its OpenSSL-compatible symbols; keep them
# inside the SDK so they cannot interpose over a host's own libssl/libcrypto.
if (RADAPTER_FETCHED_SSL AND NOT RADAPTER_STATIC AND UNIX AND NOT APPLE)
    target_link_options(radapter-sdk PRIVATE LINKER:--exclude-libs,libssl.a:libcrypto.a:libjitterentropy.a)
endif()
if (MSVC)
    target_compile_options(radapter-sdk PRIVATE /Zc:__cplusplus)
elseif(CMAKE_CXX_COMPILER_ID MATCHES ".*Clang")
    target_compile_options(radapter-sdk PRIVATE -Wno-old-style-cast -Wno-nested-anon-types)
else()
    target_compile_options(radapter-sdk PRIVATE -Wno-old-style-cast -Wno-stringop-overflow)
endif()

target_link_libraries(radapter-sdk PUBLIC
    llhttp
    radapter::uv
    rpcxx-future
    glua
    radapter-lua
    describe
    fmt
    libcxxcanard)

set(RADAPTER_PLUGIN_LIBS)
if ("sqlite" IN_LIST RADAPTER_SQL_PLUGINS)
    list(APPEND RADAPTER_PLUGIN_LIBS radapter::sqlite3)
endif()
if (RADAPTER_PLUGINS_WITH_SOLO)
    radapter_setup_solo(RADAPTER_SOLO_INCLUDE_DIR RADAPTER_SOLO_TARGET RADAPTER_SOLO_RUNTIME_TARGET)
    add_dependencies(radapter_runtime_build ${RADAPTER_SOLO_RUNTIME_TARGET})
    target_compile_definitions(radapter-sdk PRIVATE RADAPTER_PLUGINS_WITH_SOLO)
    target_include_directories(radapter-sdk PRIVATE ${RADAPTER_SOLO_INCLUDE_DIR})
endif()

target_link_libraries(radapter-sdk PRIVATE
    rpcxx-json
    radapter-luafs
    radapter-luasock
    radapter::zlib
    radapter::curl
    radapter::websockets
    ${RADAPTER_PLUGIN_LIBS}
    radapter::lightmodbus
    radapter::url
    radapter::zstd
    radapter::pcre2
    Boost::uuid
    Boost::coroutine2)
if (RADAPTER_PLUGINS_WITH_SOLO)
    target_link_libraries(radapter-sdk PRIVATE ${RADAPTER_SOLO_TARGET})
endif()
if (RADAPTER_MIMALLOC)
    target_link_libraries(radapter-sdk PRIVATE radapter::mimalloc)
endif()
if (RADAPTER_MUSL)
    # static libc++ is linked into the consumers of the SDK (the executables);
    # plugin DSOs resolve C++ runtime symbols from the executable via solo.
    # Keep this last: the archives provide _Unwind_* used by solo and LuaJIT,
    # and a single-pass link only resolves them when they come after those.
    target_link_libraries(radapter-sdk PUBLIC ${RADAPTER_LIBCXX_LIBRARIES} m dl)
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
    if (RADAPTER_MUSL AND RADAPTER_PLUGINS_WITH_SOLO)
        # a musl plugin is a plain ELF DSO: the SDK, libc and libc++ symbols
        # it imports resolve from the executable through the solo loader. Its
        # DT_NEEDED names the static provider the executable registers.
        if (NOT TARGET radapter_plugin_provider)
            # a stub libradapter-sdk.so: the plugin links against radapter-sdk
            # as usual and solo satisfies the soname from the executable's
            # registered symbols
            set(stub_src "${CMAKE_BINARY_DIR}/_info/radapter_provider_stub.c")
            file(WRITE "${stub_src}" "int radapter_provider_anchor = 0;\n")
            add_library(radapter_plugin_provider SHARED "${stub_src}")
            set_target_properties(radapter_plugin_provider PROPERTIES OUTPUT_NAME radapter-sdk)
            target_link_options(radapter_plugin_provider PRIVATE -nostdlib)
        endif()
        set(crt_src "${CMAKE_BINARY_DIR}/_info/radapter_plugin_crt.c")
        file(WRITE "${crt_src}" "void* __dso_handle = &__dso_handle;\n")
        target_sources(${name} PRIVATE "${crt_src}")
        radapter_usage_include_dirs(radapter-sdk RADAPTER_PLUGIN_INCLUDES)
        target_include_directories(${name} PRIVATE ${RADAPTER_PLUGIN_INCLUDES})
        target_link_options(${name} PRIVATE -nostdlib -Wl,--no-as-needed)
        target_link_libraries(${name} PRIVATE radapter_plugin_provider)
    else()
        target_link_libraries(${name} PUBLIC radapter-sdk)
    endif()
endfunction()

if (NOT RADAPTER_SDK_ONLY)
    add_executable(radapter ./app/main.cpp)
    target_link_libraries(radapter PRIVATE
        argparse
        efsw-static
        radapter-sdk)
    if (RADAPTER_MIMALLOC)
        target_link_libraries(radapter PRIVATE radapter::mimalloc)
    endif()
    install(TARGETS radapter EXPORT radapter-config COMPONENT radapter_runtime)

    if (NOT RADAPTER_STATIC OR RADAPTER_PLUGINS_WITH_SOLO)
        create_radapter_plugin(radapter_test_plugin
            FILES plugins/test.cpp
        )

        create_radapter_plugin(radapter_bench_plugin
            FILES bench/bench_plugin.cpp
        )
    endif()

    if (NOT RADAPTER_STATIC)
        add_custom_target(bench
            COMMAND $<TARGET_FILE:radapter> ${CMAKE_CURRENT_SOURCE_DIR}/bench/run_all.lua
            DEPENDS radapter radapter_bench_plugin
            USES_TERMINAL)
    endif()
endif()

if (RADAPTER_BUILD_PQ)
    add_subdirectory(plugins/pq)
endif()

if (RADAPTER_GUI)
    add_subdirectory(plugins/gui)
endif()

if (RADAPTER_ROS2)
    add_subdirectory(plugins/ros)
endif()


if (NOT RADAPTER_SDK_ONLY)
enable_testing()

if (RADAPTER_PLUGINS_WITH_SOLO)
    add_test(NAME plugin_solo
        COMMAND radapter ${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/check.lua load
            radapter_test_plugin $<TARGET_FILE_DIR:radapter> $<TARGET_FILE:radapter_test_plugin>)
    set_tests_properties(plugin_solo PROPERTIES TIMEOUT 30)
endif()

if (NOT RADAPTER_STATIC)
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

add_test(NAME exit_code
    COMMAND ${CMAKE_COMMAND}
        -DRADAPTER=$<TARGET_FILE:radapter>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/exit_code.cmake)
set_tests_properties(exit_code PROPERTIES TIMEOUT 120)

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
    set(_skip_test FALSE)
    if(test_name STREQUAL "can" OR test_name STREQUAL "can_cyphal" OR test_name STREQUAL "can_exit")
        if(NOT "virtualcan" IN_LIST RADAPTER_CAN_PLUGINS)
            set(_skip_test TRUE)
        endif()
    elseif(test_name STREQUAL "can_socketcan")
        if(NOT "socketcan" IN_LIST RADAPTER_CAN_PLUGINS)
            set(_skip_test TRUE)
        endif()
    elseif(test_name STREQUAL "sql" OR test_name STREQUAL "smoke")
        if(NOT "sqlite" IN_LIST RADAPTER_SQL_PLUGINS)
            set(_skip_test TRUE)
        endif()
    endif()
    if(_skip_test)
        message(STATUS "Skipping test ${test_name}: its backend plugin is not built")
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
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    set_tests_properties("${test_name}" PROPERTIES TIMEOUT 10)
    if(test_name MATCHES "^can")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 30)
    endif()
    if(test_name MATCHES "^modbus_rtu$|^serial$")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 20)
    endif()
endforeach()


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

if (TARGET radapter_runtime_build)
    radapter_add_runtime_dependencies(${CMAKE_SOURCE_DIR})
endif()
