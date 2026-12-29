cmake_minimum_required(VERSION 3.16)

project(radapter
    LANGUAGES C CXX ASM
    VERSION 3.0.1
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

option(RADAPTER_STATIC "Compile SDK as static lib: disables runtime plugins (see RADAPTER_STATIC_PLUGINS)" OFF)
option(RADAPTER_SDK_ONLY "Build only radapter-sdk (embedding / plugin development)" OFF)
option(RADAPTER_ROS2 "Build the ROS2 plugin" OFF)
# An SDK-only build makes what its plugin options select; plain libpq is not
# pulled in unless asked for (the Docker images pass it explicitly).
if (RADAPTER_SDK_ONLY AND NOT DEFINED RADAPTER_PQ)
    set(RADAPTER_PQ_DEFAULT OFF)
else()
    set(RADAPTER_PQ_DEFAULT ON)
endif()
option(RADAPTER_PQ "Build the libpq SQL plugin (compiled into the executable by default, see RADAPTER_STATIC_PLUGINS)" ${RADAPTER_PQ_DEFAULT})
option(RADAPTER_PREFER_SYSTEM_LIBS
    "Use installed system libraries when found; a CPM fetch is the fallback (libpq and LuaJIT are always system)" ON)
option(RADAPTER_JIT "Use LuaJIT runtime instead of PUC Rio LUA" OFF)
option(RADAPTER_JIT_STATIC "Link LuaJIT statically if JIT is enabled" OFF)
option(RADAPTER_MUSL "Fully static musl + Alpine libstdc++ binary; plugins through solo (Clang only)" OFF)
option(RADAPTER_MIMALLOC "Use mimalloc as the allocator" OFF)
option(RADAPTER_LTO "Build with link-time optimization (LTO)" OFF)
option(RADAPTER_COVERAGE "Instrument the engine, plugins and tests for code coverage (see scripts/coverage.sh)" OFF)

if (RADAPTER_COVERAGE)
    if (RADAPTER_MUSL)
        message(FATAL_ERROR "radapter: RADAPTER_COVERAGE cannot be combined with RADAPTER_MUSL "
            "(the profiling runtime does not link into the static-pie executable)")
    endif()
    if (RADAPTER_LTO)
        message(FATAL_ERROR "radapter: RADAPTER_COVERAGE and RADAPTER_LTO are mutually exclusive")
    endif()
    if (NOT CMAKE_CXX_COMPILER_ID MATCHES "^(.*Clang|GNU)$")
        message(FATAL_ERROR "radapter: RADAPTER_COVERAGE supports Clang (source-based) and GCC (gcov), "
            "not ${CMAKE_CXX_COMPILER_ID}")
    endif()
endif()

# The GUI capability is resolved here, before the plugin list, because the
# default static plugin list includes gui only when the GUI build is on.
# plugins/gui/CMakeLists.txt just builds the plugin when RADAPTER_GUI is on.
set(RADAPTER_GUI_BOOL 0)
if (RADAPTER_MUSL)
    # The musl core links no Qt and builds no plugins: the GUI plugin is built
    # separately against a glibc SDK.
    set(RADAPTER_GUI OFF)
else()
    if (NOT DEFINED RADAPTER_GUI)
        set(RADAPTER_GUI "AUTO" CACHE STRING
            "GUI capabilities: AUTO (enable when the Qt GUI dev packages are found), ON, OFF")
    endif()
    if (CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR AND DEFINED CACHE{RADAPTER_GUI})
        set_property(CACHE RADAPTER_GUI PROPERTY STRINGS AUTO ON OFF)
    endif()

    set(_gui_components Gui Qml Quick Widgets)
    find_package(Qt6 QUIET COMPONENTS ${_gui_components})
    set(_gui_found)
    set(_gui_missing)
    foreach(_component IN LISTS _gui_components)
        if (TARGET Qt6::${_component})
            list(APPEND _gui_found "${_component}")
        else()
            list(APPEND _gui_missing "${_component}")
        endif()
    endforeach()
    string(TOUPPER "${RADAPTER_GUI}" _gui_setting)
    if (_gui_setting STREQUAL "AUTO" AND NOT CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
        message(WARNING "RADAPTER_GUI=AUTO is resolved inside radapter and does not propagate "
            "to the embedding project; pass ON or OFF explicitly if it inspects the value.")
    endif()
    string(REPLACE ";" " " _gui_found "${_gui_found}")
    if (NOT _gui_found)
        set(_gui_found "none")
    endif()
    string(REPLACE ";" " " _gui_missing "${_gui_missing}")

    if (_gui_setting STREQUAL "AUTO")
        if (_gui_missing)
            set(RADAPTER_GUI OFF)
        else()
            set(RADAPTER_GUI ON)
        endif()
    elseif (RADAPTER_GUI)
        if (_gui_missing)
            message(FATAL_ERROR "RADAPTER_GUI=${_gui_setting} requires the Qt GUI "
                "development packages, but these components were not found: ${_gui_missing}. "
                "Install qt6-base-dev and qt6-declarative-dev, or use RADAPTER_GUI=AUTO/OFF.")
        endif()
        set(RADAPTER_GUI ON)
    else()
        set(RADAPTER_GUI OFF)
    endif()

    if (RADAPTER_GUI)
        set(_gui_report "radapter: RADAPTER_GUI=${_gui_setting} -> GUI build")
        set(RADAPTER_GUI_BOOL 1)
    else()
        set(_gui_report "radapter: RADAPTER_GUI=${_gui_setting} -> headless build")
    endif()
    string(APPEND _gui_report " (Qt GUI components found: ${_gui_found}")
    if (_gui_missing)
        string(APPEND _gui_report ", missing: ${_gui_missing}")
    endif()
    string(APPEND _gui_report ")")
    message(STATUS "${_gui_report}")
endif()

# Plugins listed here are compiled into the executable and register themselves
# at startup (load_plugin resolves them by name in memory). The default is
# every available stock plugin — pq, gui, test — in a normal shared-SDK build
# too; runtime plugins still load beside them, the registry is consulted first.
# A static SDK (RADAPTER_STATIC) has no dynamic loading at all, and the musl
# build keeps its glibc plugins as solo DSOs. The ros plugin is a distribution
# of its own and is never compiled in by default.
set(_static_plugins_default)
if (NOT RADAPTER_MUSL AND NOT RADAPTER_SDK_ONLY)
    if (RADAPTER_PQ)
        list(APPEND _static_plugins_default pq)
    endif()
    if (RADAPTER_GUI)
        list(APPEND _static_plugins_default gui)
    endif()
    list(APPEND _static_plugins_default test)
endif()
set(RADAPTER_STATIC_PLUGINS "${_static_plugins_default}" CACHE STRING
    "Plugins compiled into the executable (not RADAPTER_MUSL): semicolon list of pq, gui, ros, test")
set(RADAPTER_STATIC_PLUGIN_TARGETS)
if (RADAPTER_STATIC_PLUGINS)
    if (RADAPTER_MUSL)
        message(FATAL_ERROR "RADAPTER_STATIC_PLUGINS cannot be used with RADAPTER_MUSL: "
            "the musl core builds no plugins")
    endif()
    if (RADAPTER_SDK_ONLY)
        message(FATAL_ERROR "RADAPTER_STATIC_PLUGINS compiles the plugins into the radapter executable, "
            "so it cannot be combined with RADAPTER_SDK_ONLY")
    endif()
    set(_static_plugins_available pq gui ros test)
    set(_static_plugins_seen)
    foreach(name IN LISTS RADAPTER_STATIC_PLUGINS)
        if (NOT name IN_LIST _static_plugins_available)
            message(FATAL_ERROR "RADAPTER_STATIC_PLUGINS: unknown plugin '${name}' (available: ${_static_plugins_available})")
        endif()
        if (name IN_LIST _static_plugins_seen)
            message(FATAL_ERROR "RADAPTER_STATIC_PLUGINS: plugin '${name}' is listed more than once")
        endif()
        list(APPEND _static_plugins_seen "${name}")
        if (name STREQUAL "pq")
            list(APPEND RADAPTER_STATIC_PLUGIN_TARGETS radapter_pq)
        elseif (name STREQUAL "gui")
            list(APPEND RADAPTER_STATIC_PLUGIN_TARGETS radapter_gui)
        elseif (name STREQUAL "ros")
            list(APPEND RADAPTER_STATIC_PLUGIN_TARGETS radapter_ros)
        elseif (name STREQUAL "test")
            list(APPEND RADAPTER_STATIC_PLUGIN_TARGETS radapter_test_plugin_static)
        endif()
    endforeach()
    if ("gui" IN_LIST RADAPTER_STATIC_PLUGINS AND NOT RADAPTER_GUI)
        set(_gui_missing_note "")
        if (_gui_missing)
            string(APPEND _gui_missing_note ", missing Qt components: ${_gui_missing}")
        endif()
        message(FATAL_ERROR "RADAPTER_STATIC_PLUGINS: 'gui' is selected but the GUI build is off "
            "(RADAPTER_GUI=${_gui_setting}${_gui_missing_note})")
    endif()
    if ("ros" IN_LIST RADAPTER_STATIC_PLUGINS)
        set(RADAPTER_ROS2 ON)
    endif()
endif()

if (RADAPTER_STATIC AND NOT RADAPTER_MUSL AND RADAPTER_GUI
    AND NOT "gui" IN_LIST RADAPTER_STATIC_PLUGINS)
    message(FATAL_ERROR "RADAPTER_GUI=ON in a static build needs the gui plugin compiled in: "
        "add gui to RADAPTER_STATIC_PLUGINS (a static SDK cannot load a runtime GUI plugin)")
endif()

set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

# Thin archives index the build-tree objects instead of copying them. The one
# static library that is an installed product, the static SDK, must stay
# self-contained (the musl build installs nothing from its SDK).
if (CMAKE_CXX_COMPILER_ID MATCHES ".*Clang" AND NOT MSVC
    AND NOT (RADAPTER_STATIC AND NOT RADAPTER_MUSL))
    foreach(_lang C CXX ASM)
        set(CMAKE_${_lang}_ARCHIVE_CREATE "<CMAKE_AR> qcT <TARGET> <LINK_FLAGS> <OBJECTS>")
    endforeach()
endif()

# Builtin backend plugins are linked into radapter-sdk; excluded plugins are not
# compiled and their dependencies are not required.
set(RADAPTER_SQL_PLUGINS "sqlite" CACHE STRING
    "Builtin SQL backend plugins to include (semicolon list; empty for none)")
set(RADAPTER_CAN_PLUGINS "virtualcan;socketcan" CACHE STRING
    "Builtin CAN backend plugins to include (semicolon list; empty for none)")

# libpq is a system glibc library, so it can only be a runtime plugin of a
# glibc build, or compiled in as a static plugin (RADAPTER_STATIC_PLUGINS).
set(RADAPTER_BUILD_PQ ${RADAPTER_PQ})
if ("pq" IN_LIST RADAPTER_STATIC_PLUGINS)
    set(RADAPTER_BUILD_PQ ON)
elseif (RADAPTER_STATIC OR RADAPTER_MUSL)
    set(RADAPTER_BUILD_PQ OFF)
endif()

set(RADAPTER_PLUGIN_SRC)
set(RADAPTER_BUILTIN_PLUGIN_NAMES)
foreach(kind sql can)
    string(TOUPPER ${kind} KIND)
    file(GLOB _available CONFIGURE_DEPENDS LIST_DIRECTORIES true
        RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/src/plugin/${kind}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/plugin/${kind}/*")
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
        file(GLOB _plugin_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/plugin/${kind}/${name}/*.cpp")
        list(APPEND RADAPTER_PLUGIN_SRC ${_plugin_srcs})
    endforeach()
endforeach()

if (RADAPTER_JIT_STATIC)
    set(RADAPTER_JIT ON)
endif()
if (RADAPTER_MUSL AND NOT RADAPTER_JIT)
    message(FATAL_ERROR "RADAPTER_MUSL requires RADAPTER_JIT: the musl build compiles LuaJIT "
        "from source into its graph (deps/CMakeLists.txt); the PUC Lua runtime is not wired "
        "for it (scripts/Dockerfile.* pass -DRADAPTER_JIT=ON)")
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
radapter_setup_static_runtime()
# After the runtime flags: the IPO probe must compile for the same target libc
# and standard library as everything else. CMP0138 forwards CMAKE_<LANG>_FLAGS
# to the probe project; without it a cross build links the host's crt/libc.
if (RADAPTER_LTO)
    if (RADAPTER_MUSL)
        # the probe project gets no CMAKE_EXE_LINKER_FLAGS (lld, -static-pie),
        # so a cross probe links the host's crt; clang with lld does ThinLTO
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
        message(STATUS "radapter: LTO enabled")
    else()
        if (POLICY CMP0138)
            cmake_policy(SET CMP0138 NEW)
        endif()
        include(CheckIPOSupported)
        check_ipo_supported(RESULT radapter_ipo_ok OUTPUT radapter_ipo_error LANGUAGES C CXX)
        if (NOT radapter_ipo_ok)
            message(FATAL_ERROR "radapter: RADAPTER_LTO: the toolchain cannot do IPO: ${radapter_ipo_error}")
        endif()
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
        message(STATUS "radapter: LTO enabled")
    endif()
endif()
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/deps)
include(deps/Ssl.cmake)

add_subdirectory(deps)

# After the deps on purpose: the flags are directory properties, so the fetched
# third-party libraries built above stay uninstrumented and only the SDK, the
# plugins, the executable and the tests carry coverage counters.
if (RADAPTER_COVERAGE)
    if (CMAKE_CXX_COMPILER_ID MATCHES ".*Clang")
        add_compile_options(-fprofile-instr-generate -fcoverage-mapping)
        add_link_options(-fprofile-instr-generate)
        set(RADAPTER_COVERAGE_KIND llvm CACHE INTERNAL "Coverage instrumentation flavour")
    else()
        add_compile_options(--coverage)
        add_link_options(--coverage)
        set(RADAPTER_COVERAGE_KIND gcov CACHE INTERNAL "Coverage instrumentation flavour")
    endif()
    message(STATUS "radapter: RADAPTER_COVERAGE=${RADAPTER_COVERAGE_KIND} instrumentation enabled")
endif()

get_build_identity(RADAPTER)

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
list(FILTER RADAPTER_SRC EXCLUDE REGEX "src/(embed/embed_tool\\.cpp|plugin/(sql|can)/)")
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
            "host-built radapter-embed> (src/embed/embed_tool.cpp, built for the host)")
    endif()
    set(radapter_embed_cmd ${RADAPTER_EMBED_TOOL})
    list(APPEND embed_deps ${RADAPTER_EMBED_TOOL})
else()
    add_executable(radapter-embed EXCLUDE_FROM_ALL src/embed/embed_tool.cpp)
    target_link_libraries(radapter-embed PRIVATE radapter::zstd)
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

# The blob is built by its own target. As a generated source of radapter-sdk it
# would inherit the SDK's link libraries as order-only prerequisites of the embed
# step, which holds every SDK object behind the whole dependency build.
if (WIN32)
    set(RADAPTER_EMBED_SRC ${embed_stub})
else()
    add_library(radapter_embed_blob OBJECT ${embed_stub})
    set(RADAPTER_EMBED_SRC $<TARGET_OBJECTS:radapter_embed_blob>)
endif()

set(RADAPTER_ALL_SRC ${RADAPTER_SRC} ${RADAPTER_TOPLEVEL_SRC} ${RADAPTER_HEADERS} ${RADAPTER_EMBED_SRC})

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

# LuaJIT, glua and libuv stay behind the SDK: the public headers see lua_State as
# an opaque pointer and Loop as a pimpl, so a plugin needs neither their headers
# nor their libraries
target_link_libraries(radapter-sdk PUBLIC
    llhttp
    rpcxx-future
    describe
    fmt
    libcxxcanard)

set(RADAPTER_PLUGIN_LIBS)
if ("sqlite" IN_LIST RADAPTER_SQL_PLUGINS)
    list(APPEND RADAPTER_PLUGIN_LIBS radapter::sqlite3)
endif()
if (RADAPTER_MUSL)
    radapter_setup_solo(RADAPTER_SOLO_INCLUDE_DIR RADAPTER_SOLO_TARGET RADAPTER_SOLO_RUNTIME_TARGET)
    add_dependencies(radapter_runtime_build ${RADAPTER_SOLO_RUNTIME_TARGET})
    target_compile_definitions(radapter-sdk PRIVATE RADAPTER_MUSL)
    target_include_directories(radapter-sdk PRIVATE ${RADAPTER_SOLO_INCLUDE_DIR})
endif()

target_link_libraries(radapter-sdk PRIVATE
    radapter::uv
    glua
    radapter-lua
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
    radapter::lz4
    radapter::pcre2
    Boost::uuid
    Boost::coroutine2)
if (RADAPTER_MUSL)
    target_link_libraries(radapter-sdk PRIVATE ${RADAPTER_SOLO_TARGET})
endif()
if (RADAPTER_MIMALLOC AND NOT RADAPTER_STATIC)
    target_link_libraries(radapter-sdk PRIVATE radapter::mimalloc)
endif()

install(TARGETS radapter-sdk EXPORT radapter-config COMPONENT radapter_runtime)
# Component-install is on, so the SDK headers must be named explicitly or they
# land in Unspecified and are dropped from the install.
install(DIRECTORY include/radapter DESTINATION include COMPONENT radapter_runtime)
install(FILES ${CMAKE_BINARY_DIR}/_info/radapter_info.hpp DESTINATION include/radapter
    COMPONENT radapter_runtime)

# A plugin is an ordinary shared object linked against radapter-sdk. Under the
# musl build the SDK is static and the plugin is built separately, against a
# glibc SDK (RADAPTER_SDK_ONLY); solo binds its SDK symbols to the executable.
# Plugins selected in RADAPTER_STATIC_PLUGINS are compiled into the executable
# instead: an object library (RADAPTER_STATIC_PLUGIN) that registers itself from
# a static initializer and is linked into the radapter target.
function(create_radapter_plugin name)
    set(options)
    set(args)
    set(multi_args FILES)
    cmake_parse_arguments(PARSE_ARGV 0 ARG "${options}" "${args}" "${multi_args}")

    if (name IN_LIST RADAPTER_STATIC_PLUGIN_TARGETS)
        add_library(${name} OBJECT ${ARG_FILES})
        target_compile_definitions(${name} PRIVATE RADAPTER_STATIC_PLUGIN)
    else()
        add_library(${name} SHARED ${ARG_FILES})
    endif()
    target_link_libraries(${name} PUBLIC radapter-sdk)
endfunction()

if (NOT RADAPTER_STATIC)
    create_radapter_plugin(radapter_test_plugin
        FILES plugins/test.cpp
    )

    create_radapter_plugin(radapter_bench_plugin
        FILES bench/bench_plugin.cpp
    )
endif()
if ("test" IN_LIST RADAPTER_STATIC_PLUGINS)
    # a second copy, compiled into the executable; the shared one above stays
    # for the plugin_search test and examples/plugin.lua
    create_radapter_plugin(radapter_test_plugin_static
        FILES plugins/test.cpp
    )
endif()

if (NOT RADAPTER_SDK_ONLY)
    set(RADAPTER_EXE_LIBS argparse::argparse efsw-static radapter-sdk)
    if (RADAPTER_MIMALLOC)
        list(APPEND RADAPTER_EXE_LIBS radapter::mimalloc)
    endif()
    # One object for both executables: the musl build links main.cpp twice
    # (radapter-exports is the first link the export list comes from).
    add_library(radapter_main OBJECT ./app/main.cpp)
    target_link_libraries(radapter_main PRIVATE ${RADAPTER_EXE_LIBS})
    add_executable(radapter $<TARGET_OBJECTS:radapter_main>)
    target_link_libraries(radapter PRIVATE ${RADAPTER_EXE_LIBS})
    if (RADAPTER_MUSL)
        # Two links. The first puts the SDK API libraries into their own
        # sections (cmake/musl_sdk_sections.ld) and keeps a full symbol table;
        # cmake/sdk_exports.py turns the symbols found there into the version
        # script of the second link, which exports exactly those names. The
        # executable is static-pie, so the result is its .dynsym: the SDK API
        # that src/plugin/plugin_provider.cpp registers for solo, and an
        # allocated section that strip leaves in place. The flag goes to the
        # linker directly — the clang driver drops -rdynamic on a static-pie
        # link.
        target_compile_definitions(radapter_main PRIVATE RADAPTER_MUSL)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(sdk_sections "${CMAKE_CURRENT_SOURCE_DIR}/cmake/musl_sdk_sections.ld")
        set(sdk_exports "${CMAKE_BINARY_DIR}/_info/radapter_sdk_exports.map")
        add_executable(radapter_exports EXCLUDE_FROM_ALL $<TARGET_OBJECTS:radapter_main>)
        target_link_libraries(radapter_exports PRIVATE ${RADAPTER_EXE_LIBS})
        set_target_properties(radapter_exports PROPERTIES OUTPUT_NAME radapter-exports)
        add_custom_command(OUTPUT "${sdk_exports}"
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdk_exports.py"
                $<TARGET_FILE:radapter_exports> "${sdk_exports}"
            DEPENDS radapter_exports "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdk_exports.py"
            COMMENT "radapter: SDK export list from the first link"
            VERBATIM)
        add_custom_target(radapter_sdk_exports DEPENDS "${sdk_exports}")
        add_dependencies(radapter radapter_sdk_exports)
        foreach(exe radapter radapter_exports)
            # The first link exports too: under LTO, only exported
            # default-visibility definitions survive internalization, and the
            # export list is read from that link's symbols.
            target_link_options(${exe} PRIVATE
                "LINKER:-T,${sdk_sections}" "LINKER:--export-dynamic")
            set_property(TARGET ${exe} APPEND PROPERTY LINK_DEPENDS "${sdk_sections}")
        endforeach()
        target_link_options(radapter PRIVATE
            "LINKER:--version-script=${sdk_exports}"
            # crtbegin's frame_dummy would register the main image's FDEs with
            # libgcc (a sort over every FDE); the unwinder finds them through
            # dl_iterate_phdr, so app/main.cpp's wrap is a no-op.
            "LINKER:--wrap=__register_frame_info"
            "LINKER:--wrap=__deregister_frame_info")
        set_property(TARGET radapter APPEND PROPERTY LINK_DEPENDS "${sdk_exports}")
    endif()
    install(TARGETS radapter EXPORT radapter-config COMPONENT radapter_runtime)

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

# The musl core is the solo host; the GUI is the radapter_gui plugin, a shared
# runtime plugin or one compiled into the executable (RADAPTER_STATIC_PLUGINS).
if (NOT RADAPTER_MUSL)
    add_subdirectory(plugins/gui)
endif()
set(RADAPTER_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
configure_file(cmake/radapter_info.hpp.in ${CMAKE_BINARY_DIR}/_info/radapter_info.hpp)

if (RADAPTER_ROS2)
    # a project of its own: built on demand (--target radapter_ros), never by the
    # default build, and not part of the distribution binaries
    add_subdirectory(plugins/ros EXCLUDE_FROM_ALL)
endif()

if (RADAPTER_STATIC_PLUGIN_TARGETS)
    foreach(target IN LISTS RADAPTER_STATIC_PLUGIN_TARGETS)
        target_link_libraries(radapter PRIVATE ${target})
    endforeach()
endif()


if (NOT RADAPTER_SDK_ONLY)
enable_testing()

# The musl core builds no plugins: plugin_solo loads a test plugin built
# against a glibc SDK (RADAPTER_SDK_ONLY=ON in a separate build directory).
set(RADAPTER_TEST_PLUGIN "" CACHE FILEPATH
    "libradapter_test_plugin.so built against a glibc SDK; loaded by the musl build's plugin_solo test")

if (RADAPTER_MUSL)
    if (RADAPTER_TEST_PLUGIN)
        get_filename_component(_test_plugin_dir "${RADAPTER_TEST_PLUGIN}" DIRECTORY)
        add_test(NAME plugin_solo
            COMMAND radapter ${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/check.lua load
                radapter_test_plugin $<TARGET_FILE_DIR:radapter> ${RADAPTER_TEST_PLUGIN})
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
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/search.cmake)
    set_tests_properties(plugin_search PROPERTIES TIMEOUT 30)
endif()

if ("test" IN_LIST RADAPTER_STATIC_PLUGINS)
    add_test(NAME plugin_static
        COMMAND radapter ${CMAKE_CURRENT_SOURCE_DIR}/tests/plugins/check.lua load
            radapter_test_plugin $<TARGET_FILE_DIR:radapter> radapter_test_plugin)
    set_tests_properties(plugin_static PROPERTIES TIMEOUT 30)
endif()

add_test(NAME exit_code
    COMMAND ${CMAKE_COMMAND}
        -DRADAPTER=$<TARGET_FILE:radapter>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/exit_code.cmake)
set_tests_properties(exit_code PROPERTIES TIMEOUT 120)

add_test(NAME cli
    COMMAND ${CMAKE_COMMAND}
        -DRADAPTER=$<TARGET_FILE:radapter>
        -DGUI_BUILD=${RADAPTER_GUI_BOOL}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli.cmake)
set_tests_properties(cli PROPERTIES TIMEOUT 60)

add_test(NAME gui_help
    COMMAND ${CMAKE_COMMAND}
        -DRADAPTER=$<TARGET_FILE:radapter>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/gui_help.cmake)
set_tests_properties(gui_help PROPERTIES TIMEOUT 30)

# A relative QML path resolves against the Lua script file, not the working
# directory (ctest runs these from the build directory).
add_test(NAME qml_relative
    COMMAND radapter ${CMAKE_CURRENT_SOURCE_DIR}/tests/qml_relative/page.lua)
set_tests_properties(qml_relative PROPERTIES TIMEOUT 30)

if (UNIX AND RADAPTER_GUI_BOOL
    AND (NOT RADAPTER_STATIC OR "gui" IN_LIST RADAPTER_STATIC_PLUGINS))
    add_test(NAME qml_relative_gui
        COMMAND radapter --gui ${CMAKE_CURRENT_SOURCE_DIR}/tests/qml_relative/worker.lua)
    set_tests_properties(qml_relative_gui PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME qml_functions_gui
        COMMAND radapter --gui ${CMAKE_CURRENT_SOURCE_DIR}/tests/qml_functions/worker.lua)
    set_tests_properties(qml_functions_gui PROPERTIES TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME gui_tester
        COMMAND radapter --gui --tags ${CMAKE_CURRENT_SOURCE_DIR}/tests/gui_tester/worker.lua)
    set_tests_properties(gui_tester PROPERTIES TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME gui_item_root
        COMMAND radapter --gui ${CMAKE_CURRENT_SOURCE_DIR}/tests/gui_tester/item_root.lua)
    add_test(NAME gui_shutdown
        COMMAND radapter --gui ${CMAKE_CURRENT_SOURCE_DIR}/tests/gui_tester/shutdown.lua)
    add_test(NAME gui_qt_quit
        COMMAND radapter --gui ${CMAKE_CURRENT_SOURCE_DIR}/tests/gui_tester/qt_quit.lua)
    set_tests_properties(gui_item_root gui_shutdown gui_qt_quit PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

add_executable(qmlcore_test tests/qmlcore.cpp)
target_link_libraries(qmlcore_test PRIVATE radapter-sdk)
add_test(NAME qmlcore COMMAND qmlcore_test)
set_tests_properties(qmlcore PROPERTIES TIMEOUT 30)

add_executable(value_test tests/value.cpp)
target_link_libraries(value_test PRIVATE radapter-sdk radapter-lua)
add_test(NAME value COMMAND value_test)
set_tests_properties(value PROPERTIES TIMEOUT 30)

add_executable(backoff_test tests/backoff.cpp)
target_link_libraries(backoff_test PRIVATE radapter-sdk)
add_test(NAME backoff COMMAND backoff_test)
set_tests_properties(backoff PROPERTIES TIMEOUT 30)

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
    if(test_name STREQUAL "cli_args")
        # the same contract when the script is introduced by the "--" terminator
        add_test(
            NAME cli_args_dash
            COMMAND radapter -- "${test_file}" ${test_tail}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        )
        set_tests_properties(cli_args_dash PROPERTIES TIMEOUT 10)
    endif()
    if(test_name MATCHES "^can" OR test_name MATCHES "^modbus_"
        OR test_name STREQUAL "redis_mock" OR test_name STREQUAL "pq_mock"
        OR test_name STREQUAL "stdio" OR test_name STREQUAL "stdio_edge"
        OR test_name STREQUAL "instance_api" OR test_name STREQUAL "http_script"
        OR test_name STREQUAL "plugin_meta" OR test_name STREQUAL "builtins_edge"
        OR test_name STREQUAL "local_edge" OR test_name STREQUAL "serial_edge"
        OR test_name STREQUAL "process_edge"
        OR test_name STREQUAL "httpserver_edge" OR test_name STREQUAL "http_edge"
        OR test_name STREQUAL "websocket_edge")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 30)
    endif()
    if(test_name STREQUAL "reload" OR test_name STREQUAL "gui_record")
        set_tests_properties("${test_name}" PROPERTIES TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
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
