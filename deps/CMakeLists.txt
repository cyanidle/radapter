CPMAddPackage("gh:cyanidle/describe@3.1")
CPMAddPackage("gh:cyanidle/glua@2.1.1")
CPMAddPackage(NAME fmt
  GITHUB_REPOSITORY fmtlib/fmt
  GIT_TAG 11.0.2
  EXCLUDE_FROM_ALL YES
  SYSTEM YES
  PATCHES
    ./fmt-appender-iterator.patch
)

# argparse and efsw are only used by the executable (CLI parsing and file watching).
if (NOT RADAPTER_SDK_ONLY)
# header-only; the shorthand form also marks it SYSTEM and EXCLUDE_FROM_ALL
CPMAddPackage("gh:p-ranav/argparse@3.2")
CPMAddPackage(NAME efsw
  GITHUB_REPOSITORY SpartanJ/efsw
  GIT_TAG 0c70ed2
  EXCLUDE_FROM_ALL YES
  PATCHES
    ./efsw-char32.patch
    ./efsw-musl.patch
)
# efsw defines two libraries over the same sources; the executable links efsw-static.
if (TARGET efsw AND TARGET efsw-static)
    set_target_properties(efsw PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()
endif()

set(RPCXX_WITH_CODEGEN OFF CACHE BOOL "Build the rpcxx code generator" FORCE)
CPMAddPackage(NAME rpcxx
  GITHUB_REPOSITORY Neolant-Service/rpcxx
  GIT_SHALLOW YES
  VERSION 2.6
  EXCLUDE_FROM_ALL YES
)

# Plugins are linked against radapter-sdk but see only the SDK headers, which
# expose fmt/fut helpers out of line. Only default-visibility symbols reach a
# dynamic symbol table, so keep these libraries exported; radapter's own code
# stays hidden behind RADAPTER_API.
foreach(_exported_dep fmt rpcxx-future)
    if (TARGET ${_exported_dep})
        set_target_properties(${_exported_dep} PROPERTIES
            CXX_VISIBILITY_PRESET default
            VISIBILITY_INLINES_HIDDEN OFF)
    endif()
endforeach()

set(BOOST_ENABLE_CMAKE ON)
set(BOOST_SKIP_INSTALL_RULES ON)
set(BOOST_UUID_LINK_LIBATOMIC OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
# Additive: an embedding project that needs more of Boost (the cart's slam
# plugin wants serialization) sets BOOST_INCLUDE_LIBRARIES before adding us.
# CPM ignores a second CPMAddPackage under the same name, so this list is the
# only chance to pick the components up.
set(BOOST_INCLUDE_LIBRARIES asio context coroutine2 url uuid ${BOOST_INCLUDE_LIBRARIES})
list(REMOVE_DUPLICATES BOOST_INCLUDE_LIBRARIES)
if (WIN32)
  set(BOOST_CONTEXT_IMPLEMENTATION winfib)
elseif(CMAKE_CXX_FLAGS MATCHES "sanitize=address")
  set(BOOST_CONTEXT_IMPLEMENTATION ucontext)
endif()

CPMAddPackage(NAME Boost
    VERSION 1.92.0
    URL https://github.com/boostorg/boost/releases/download/boost-1.92.0/boost-1.92.0-cmake.7z
    URL_HASH SHA256=158852d45a7ce23de167a3dc2e57b04490829b233f06e835d5c81a65547ef68b
    EXCLUDE_FROM_ALL YES
)
# Boost's in-tree targets export their include dirs as plain -I; passing the same dirs
# as SYSTEM (GCC/Clang then ignore the -I) keeps Boost's own headers out of our warnings.
file(GLOB RADAPTER_BOOST_INCLUDE_DIRS LIST_DIRECTORIES true
    "${Boost_SOURCE_DIR}/libs/*/include"
    "${Boost_SOURCE_DIR}/libs/numeric/*/include")
set(RADAPTER_BOOST_INCLUDE_DIRS ${RADAPTER_BOOST_INCLUDE_DIRS} PARENT_SCOPE)

CPMAddPackage(NAME hiredis
  GITHUB_REPOSITORY redis/hiredis
  GIT_SHALLOW YES
  VERSION 1.5.1
  GIT_TAG v1.5.1
  OPTIONS
    "DISABLE_TESTS ON"
    "ENABLE_SSL ON"
    "ENABLE_NUGET OFF"
    "BUILD_SHARED_LIBS OFF"
  EXCLUDE_FROM_ALL YES
  PATCHES
    ./hiredis-cert_null.patch
)

set(CMAKE_THREAD_PREFER_PTHREAD TRUE)
set(THREADS_PREFER_PTHREAD_FLAG TRUE)
find_package(Threads REQUIRED)

if (TARGET efsw-static)
    target_link_libraries(efsw-static PUBLIC Threads::Threads)
endif()

include(../cmake/SystemLink.cmake)

if (RADAPTER_JIT OR RADAPTER_JIT_STATIC) #libluajit2-5.1-dev
  if (RADAPTER_MUSL)
    # the system LuaJIT is a glibc build; a musl static binary needs its own
    CPMAddPackage(NAME luajit
      URL "https://github.com/LuaJIT/LuaJIT/archive/${RADAPTER_LUAJIT_COMMIT}.tar.gz"
      URL_HASH SHA256=${RADAPTER_LUAJIT_SHA256}
      DOWNLOAD_ONLY YES
    )
    set(luajit_build_dir "${RADAPTER_RUNTIME_DIR}/luajit")
    set(luajit_archive "${luajit_build_dir}/src/libluajit.a")
    set(luajit_extra_args)
    if (RADAPTER_MUSL_CROSS)
        list(APPEND luajit_extra_args "TARGET_AR=${CMAKE_AR} rcus")
    endif()
    add_custom_command(OUTPUT "${luajit_archive}"
      COMMAND ${CMAKE_COMMAND} -E copy_directory "${luajit_SOURCE_DIR}" "${luajit_build_dir}"
      COMMAND ${CMAKE_COMMAND} -E chdir "${luajit_build_dir}/src"
        "${RADAPTER_MAKE_EXE}" -j${RADAPTER_RT_JOBS}
        BUILDMODE=static libluajit.a
        "CC=${CMAKE_C_COMPILER} ${RADAPTER_MUSL_FLAGS}"
        "HOST_CC=${CMAKE_C_COMPILER}"
        TARGET_SYS=Linux
        ${luajit_extra_args}
      COMMENT "Building LuaJIT (musl)"
      VERBATIM)
    add_custom_target(radapter_runtime_luajit DEPENDS "${luajit_archive}")
    add_dependencies(radapter_runtime_build radapter_runtime_luajit)
    add_library(radapter-lua INTERFACE)
    target_include_system_directories(radapter-lua INTERFACE "${luajit_build_dir}/src")
    target_link_libraries(radapter-lua INTERFACE
      "${luajit_build_dir}/src/libluajit.a" ${CMAKE_DL_LIBS} m)
  else()
  find_package(luajit)
  if (luajit_FOUND)
    add_library(radapter-lua INTERFACE)
    target_link_libraries(radapter-lua INTERFACE luajit::luajit)
    if (WIN32)
      string(TOUPPER "${CMAKE_BUILD_TYPE}" _luajit_cfg)
      set(_luajit_bin_var "luajit_BIN_DIRS_${_luajit_cfg}")
      if (DEFINED ${_luajit_bin_var})
        # the LuaJIT DLL of the conan package; the exe links only its import lib
        install(FILES "${${_luajit_bin_var}}/lua51.dll" DESTINATION bin
            COMPONENT radapter_runtime)
      endif()
    endif()
  else()
    find_package(PkgConfig REQUIRED QUIET)
    pkg_check_modules(LJIT luajit REQUIRED)
    add_library(radapter-lua INTERFACE)
    target_include_system_directories(radapter-lua INTERFACE ${LJIT_INCLUDE_DIRS})
    target_link_directories(radapter-lua INTERFACE ${LJIT_LIBRARY_DIRS})
    if (RADAPTER_JIT_STATIC)
      # a bare -lluajit-5.1 picks the shared object when both are installed
      find_file(RADAPTER_LUAJIT_STATIC NAMES libluajit-5.1.a libluajit.a
          PATHS ${LJIT_LIBRARY_DIRS} NO_DEFAULT_PATH)
      if (NOT RADAPTER_LUAJIT_STATIC)
        message(FATAL_ERROR "RADAPTER_JIT_STATIC requires a static LuaJIT archive "
            "(libluajit-5.1.a) in ${LJIT_LIBRARY_DIRS}; install libluajit2-5.1-dev")
      endif()
      set(_luajit_extra ${LJIT_STATIC_LIBRARIES})
      list(REMOVE_ITEM _luajit_extra luajit-5.1 luajit)
      target_link_libraries(radapter-lua INTERFACE ${RADAPTER_LUAJIT_STATIC} ${_luajit_extra})
    else() #RADAPTER_JIT
      target_link_libraries(radapter-lua INTERFACE ${LJIT_LIBRARIES})
    endif()
  endif()
  endif() #RADAPTER_MUSL
else()
  CPMAddPackage(NAME lua
    URL https://www.lua.org/ftp/lua-5.4.7.tar.gz
    URL_HASH SHA256=9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30
    VERSION 5.4.7
    DOWNLOAD_ONLY YES
  )
  set(lua_src_dir ${lua_SOURCE_DIR})
  file(GLOB LUA_SRC_FILES CONFIGURE_DEPENDS ${lua_src_dir}/src/*.c)
  list(REMOVE_ITEM LUA_SRC_FILES "${lua_src_dir}/src/lua.c" "${lua_src_dir}/src/luac.c")
  add_library(radapter-lua STATIC ${LUA_SRC_FILES})
  target_include_system_directories(radapter-lua PUBLIC ${lua_src_dir}/src)
  target_compile_definitions(radapter-lua PRIVATE LUA_USE_DLOPEN)
  if (WIN32)
      CPMAddPackage("gh:dlfcn-win32/dlfcn-win32@1.4.1")
  endif()
  target_link_libraries(radapter-lua PUBLIC dl)
  if (UNIX)
      target_link_libraries(radapter-lua PUBLIC m)
      target_compile_definitions(radapter-lua PRIVATE LUA_USE_POSIX)
  endif()
  set(lua_luac ${lua_SOURCE_DIR}/src/luac.c)
  add_executable(radapter-luac EXCLUDE_FROM_ALL ${lua_luac})
  set_target_properties(radapter-luac PROPERTIES LINKER_LANGUAGE CXX)
  target_link_libraries(radapter-luac PRIVATE radapter-lua)
endif()


CPMAddPackage(NAME luasocket
  GITHUB_REPOSITORY lunarmodules/luasocket
  VERSION 3.1.0
  GIT_TAG v3.1.0
  GIT_SHALLOW YES
  DOWNLOAD_ONLY YES
)


set(LUASOCK_SRC
  src/luasocket.c
  src/timeout.c
  src/buffer.c
  src/io.c
  src/auxiliar.c
  src/options.c
  src/inet.c
  src/except.c
  src/select.c
  src/tcp.c
  src/udp.c
  src/compat.c
)
if (UNIX)
  list(APPEND LUASOCK_SRC src/usocket.c)
endif()
if (WIN32)
  list(APPEND LUASOCK_SRC src/wsocket.c)
endif()
list(TRANSFORM LUASOCK_SRC PREPEND ${luasocket_SOURCE_DIR}/)
add_library(radapter-luasock STATIC ${LUASOCK_SRC})
target_include_directories(radapter-luasock PRIVATE ${luasocket_SOURCE_DIR}/src)
target_link_libraries(radapter-luasock PRIVATE radapter-lua)
target_compile_definitions(radapter-luasock PRIVATE LUASOCKET_DEBUG)
if (WIN32)
    target_link_libraries(radapter-luasock PUBLIC ws2_32)
endif()


CPMAddPackage(NAME luafilesystem
  GITHUB_REPOSITORY lunarmodules/luafilesystem
  VERSION 1.8.0
  GIT_TAG v1_8_0
  GIT_SHALLOW YES
  DOWNLOAD_ONLY YES
)

set(LUAFS_SRC
  src/lfs.c
)

list(TRANSFORM LUAFS_SRC PREPEND ${luafilesystem_SOURCE_DIR}/)
add_library(radapter-luafs STATIC ${LUAFS_SRC})
target_include_directories(radapter-luafs PRIVATE ${luafilesystem_SOURCE_DIR}/src)
target_link_libraries(radapter-luafs PRIVATE radapter-lua)

CPMAddPackage(NAME libcxxcanard
  GITHUB_REPOSITORY cyanidle/libcxxcanard
  VERSION 1.0
  GIT_TAG v1.0
  GIT_SHALLOW YES
  DOWNLOAD_ONLY YES
)

# HTTP/1.1 parsing for the HttpServer worker: llhttp is the parser Node.js
# uses, so keep-alive, pipelining, chunked bodies and HEAD framing come from the
# grammar instead of a hand-written scan (and no Qt HTTP module is needed).
# Built from its sources — the upstream CMake would also want its test tree.
CPMAddPackage(NAME llhttp
  VERSION 9.4.4
  URL https://github.com/nodejs/llhttp/archive/refs/tags/release/v9.4.4.tar.gz
  DOWNLOAD_ONLY YES
)

add_library(llhttp STATIC
  ${llhttp_SOURCE_DIR}/src/llhttp.c
  ${llhttp_SOURCE_DIR}/src/api.c
  ${llhttp_SOURCE_DIR}/src/http.c
)
target_include_directories(llhttp PUBLIC ${llhttp_SOURCE_DIR}/include)


add_library(libcxxcanard STATIC ${libcxxcanard_SOURCE_DIR}/libs/libcanard/canard.c)
target_include_directories(libcxxcanard PUBLIC
  ${libcxxcanard_SOURCE_DIR}/libs
)

# Third-party libraries that replace Qt. By default every dependency is fetched and
# built from source with CPM; RADAPTER_PREFER_SYSTEM_LIBS=ON looks for an installed
# package first and falls back to CPM. libpq is always a system library.
#
# Each dependency is exposed as radapter::<name> for the code that uses it.

find_package(PkgConfig QUIET)

# radapter::<name> for a target that may itself be an alias: an alias of an alias is not allowed
function(radapter_alias name target)
    add_library(radapter_${name} INTERFACE)
    target_link_libraries(radapter_${name} INTERFACE ${target})
    add_library(radapter::${name} ALIAS radapter_${name})
endfunction()

# A system copy through pkg-config, when RADAPTER_PREFER_SYSTEM_LIBS is on.
# The caller checks TARGET radapter::<name> to know if the fetch is still needed.
function(radapter_system_dep name pkg)
    if (NOT RADAPTER_PREFER_SYSTEM_LIBS OR NOT PkgConfig_FOUND)
        return()
    endif()
    pkg_check_modules(RADAPTER_SYS_${name} QUIET IMPORTED_TARGET GLOBAL ${pkg})
    if (TARGET PkgConfig::RADAPTER_SYS_${name})
        radapter_alias(${name} PkgConfig::RADAPTER_SYS_${name})
        message(STATUS "radapter: ${name} <- system (${pkg})")
    endif()
endfunction()

radapter_system_dep(uv libuv)
if (TARGET radapter::uv)
    set(RADAPTER_UV_INCLUDES ${RADAPTER_SYS_uv_INCLUDE_DIRS})
    set(RADAPTER_UV_LIBRARIES ${RADAPTER_SYS_uv_LINK_LIBRARIES})
else()
    CPMAddPackage(NAME libuv
        GITHUB_REPOSITORY libuv/libuv
        GIT_TAG v1.53.0
        GIT_SHALLOW YES
        OPTIONS
            "LIBUV_BUILD_TESTS OFF"
            "LIBUV_BUILD_BENCHMARK OFF"
        EXCLUDE_FROM_ALL YES
    )
    if (TARGET uv_a)
        radapter_alias(uv uv_a)
        set(RADAPTER_UV_LIBRARIES uv_a)
    else()
        radapter_alias(uv uv)
        set(RADAPTER_UV_LIBRARIES uv)
    endif()
    set(RADAPTER_UV_INCLUDES ${libuv_SOURCE_DIR}/include)
    message(STATUS "radapter: uv <- fetched")
endif()

radapter_alias(asio Boost::asio)
message(STATUS "radapter: asio <- Boost")

radapter_alias(url Boost::url)
message(STATUS "radapter: url <- Boost")

radapter_system_dep(pcre2 libpcre2-8)
if (NOT TARGET radapter::pcre2)
    CPMAddPackage(NAME pcre2
        GITHUB_REPOSITORY PCRE2Project/pcre2
        GIT_TAG pcre2-10.50
        GIT_SHALLOW YES
        OPTIONS
            "PCRE2_BUILD_PCRE2GREP OFF"
            "PCRE2_BUILD_TESTS OFF"
            "BUILD_SHARED_LIBS OFF"
        EXCLUDE_FROM_ALL YES
    )
    radapter_alias(pcre2 pcre2-8)
    message(STATUS "radapter: pcre2 <- fetched")
endif()

radapter_system_dep(zlib zlib)
if (TARGET radapter::zlib)
    set(RADAPTER_ZLIB_INCLUDES ${RADAPTER_SYS_zlib_INCLUDE_DIRS})
    set(RADAPTER_ZLIB_LIBRARIES ${RADAPTER_SYS_zlib_LINK_LIBRARIES})
else()
    CPMAddPackage(NAME zlib
        GITHUB_REPOSITORY madler/zlib
        GIT_TAG v1.3.1
        GIT_SHALLOW YES
        OPTIONS
            "ZLIB_BUILD_EXAMPLES OFF"
        EXCLUDE_FROM_ALL YES
    )
    radapter_alias(zlib zlibstatic)
    message(STATUS "radapter: zlib <- fetched")
    # upstream zlib splits the headers: zlib.h in the source, the generated zconf.h
    # in the build dir; a FindZLIB consumer (curl) wants one include directory
    set(_zlib_include ${CMAKE_BINARY_DIR}/_deps/zlib-include)
    file(MAKE_DIRECTORY ${_zlib_include})
    file(COPY ${zlib_SOURCE_DIR}/zlib.h ${zlib_BINARY_DIR}/zconf.h DESTINATION ${_zlib_include})
    set(RADAPTER_ZLIB_INCLUDES ${_zlib_include})
    get_target_property(_zlib_name zlibstatic OUTPUT_NAME)
    if (NOT _zlib_name)
        set(_zlib_name zlibstatic)
    endif()
    set(RADAPTER_ZLIB_LIBRARIES
        ${zlib_BINARY_DIR}/${CMAKE_STATIC_LIBRARY_PREFIX}${_zlib_name}${CMAKE_STATIC_LIBRARY_SUFFIX})
endif()

radapter_system_dep(lz4 liblz4)
if (NOT TARGET radapter::lz4)
    CPMAddPackage(NAME lz4
        GITHUB_REPOSITORY lz4/lz4
        GIT_TAG v1.10.0
        GIT_SHALLOW YES
        SOURCE_SUBDIR build/cmake
        OPTIONS
            "LZ4_BUILD_CLI OFF"
            "LZ4_BUILD_LEGACY_LZ4C OFF"
            "BUILD_SHARED_LIBS OFF"
        EXCLUDE_FROM_ALL YES
    )
    radapter_alias(lz4 lz4)
    message(STATUS "radapter: lz4 <- fetched")
endif()

radapter_system_dep(zstd libzstd)
if (NOT TARGET radapter::zstd)
    CPMAddPackage(NAME zstd
        GITHUB_REPOSITORY facebook/zstd
        GIT_TAG v1.5.7
        GIT_SHALLOW YES
        SOURCE_SUBDIR build/cmake
        OPTIONS
            "ZSTD_BUILD_PROGRAMS OFF"
            "ZSTD_BUILD_TESTS OFF"
            "ZSTD_BUILD_SHARED OFF"
            "ZSTD_BUILD_STATIC ON"
            "ZSTD_BUILD_CONTRIB OFF"
        EXCLUDE_FROM_ALL YES
    )
    radapter_alias(zstd libzstd_static)
    message(STATUS "radapter: zstd <- fetched")
endif()

if ("sqlite" IN_LIST RADAPTER_SQL_PLUGINS)
    radapter_system_dep(sqlite3 sqlite3)
    if (NOT TARGET radapter::sqlite3)
        CPMAddPackage(NAME sqlite3
            URL https://www.sqlite.org/2024/sqlite-amalgamation-3470200.zip
            DOWNLOAD_ONLY YES
        )
        add_library(sqlite3_static STATIC ${sqlite3_SOURCE_DIR}/sqlite3.c)
        target_include_directories(sqlite3_static PUBLIC ${sqlite3_SOURCE_DIR})
        target_compile_definitions(sqlite3_static PRIVATE SQLITE_THREADSAFE=1)
        target_link_libraries(sqlite3_static PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
        if (MSVC)
            target_compile_options(sqlite3_static PRIVATE /w)
        else()
            target_compile_options(sqlite3_static PRIVATE -w)
        endif()
        radapter_alias(sqlite3 sqlite3_static)
        message(STATUS "radapter: sqlite3 <- fetched")
    endif()
endif()

radapter_system_dep(curl libcurl)
if (NOT TARGET radapter::curl)
    # A fetched libcurl looks its zlib up with find_package(ZLIB). FindZLIB inside
    # curl's directory would create an imported target its try_compile checks cannot
    # see, so describe our zlib here, in the root scope, and let FindZLIB find it there.
    if (NOT TARGET ZLIB::ZLIB)
        add_library(ZLIB::ZLIB INTERFACE IMPORTED GLOBAL)
        target_include_directories(ZLIB::ZLIB INTERFACE ${RADAPTER_ZLIB_INCLUDES})
        target_link_libraries(ZLIB::ZLIB INTERFACE ${RADAPTER_ZLIB_LIBRARIES})
        list(GET RADAPTER_ZLIB_INCLUDES 0 _zlib_include)
        list(GET RADAPTER_ZLIB_LIBRARIES 0 _zlib_library)
        set(ZLIB_INCLUDE_DIR ${_zlib_include} CACHE PATH "zlib include directory" FORCE)
        set(ZLIB_LIBRARY_RELEASE ${_zlib_library} CACHE FILEPATH "zlib library" FORCE)
        set(ZLIB_LIBRARY ${_zlib_library} CACHE FILEPATH "zlib library" FORCE)
    endif()
    set(_curl_options
        "BUILD_CURL_EXE OFF"
        "BUILD_TESTING OFF"
        "BUILD_EXAMPLES OFF"
        "CURL_DISABLE_INSTALL ON"
        "CURL_USE_OPENSSL ON"
        "HTTP_ONLY ON"
        "CURL_USE_LIBPSL OFF"
        "CURL_BROTLI OFF"
        "CURL_ZSTD OFF"
        "USE_LIBIDN2 OFF"
    )
    if (RADAPTER_MUSL)
        # the musl sysroot has none of these; the probes would find the host's
        # glibc libraries and fail to link
        list(APPEND _curl_options
            "CURL_DISABLE_LDAP ON"
            "CURL_DISABLE_LDAPS ON"
            "CURL_USE_LIBSSH2 OFF"
            "CURL_USE_LIBSSH OFF"
            "USE_NGHTTP2 OFF"
        )
    endif()
    CPMAddPackage(NAME curl
        GITHUB_REPOSITORY curl/curl
        GIT_TAG curl-8_24_0
        GIT_SHALLOW YES
        OPTIONS ${_curl_options}
        EXCLUDE_FROM_ALL YES
    )
    if (TARGET libcurl_static)
        radapter_alias(curl libcurl_static)
    elseif (TARGET libcurl)
        radapter_alias(curl libcurl)
    else()
        radapter_alias(curl CURL::libcurl)
    endif()
    if (TARGET libcurl_static AND TARGET zlibstatic)
        add_dependencies(libcurl_static zlibstatic)
    endif()
    message(STATUS "radapter: curl <- fetched")
endif()

radapter_system_dep(websockets libwebsockets)
if (NOT TARGET radapter::websockets)
    # Force the options: CPM only sets a cache entry that does not exist yet, so a
    # stale cache from an earlier configure could keep an unsupported combination
    set(LWS_WITHOUT_TESTAPPS ON CACHE BOOL "" FORCE)
    set(LWS_WITHOUT_TEST_SERVER ON CACHE BOOL "" FORCE)
    set(LWS_WITHOUT_TEST_SERVER_EXTPOLL ON CACHE BOOL "" FORCE)
    set(LWS_WITHOUT_TEST_PING ON CACHE BOOL "" FORCE)
    set(LWS_WITHOUT_TEST_CLIENT ON CACHE BOOL "" FORCE)
    set(LWS_WITH_MINIMAL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LWS_WITHOUT_DAEMONIZE ON CACHE BOOL "" FORCE)
    set(LWS_WITH_STATIC ON CACHE BOOL "" FORCE)
    set(LWS_WITH_SHARED OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_SSL ON CACHE BOOL "" FORCE)
    set(DISABLE_WERROR ON CACHE BOOL "" FORCE)
    # lws probes these by linking proper executables, which a cross build cannot do
    # before the libraries exist (and a native host OpenSSL answers for the wrong
    # library); the answers for aws-lc's OpenSSL 1.1.1 API are fixed.
    set(_lws_awslc_probes
        "LWS_HAVE_SSL_CTX_set1_param=1"
        "LWS_HAVE_SSL_SET_INFO_CALLBACK=1"
        "LWS_HAVE_X509_VERIFY_PARAM_set1_host=1"
        "LWS_HAVE_RSA_SET0_KEY=1"
        "LWS_HAVE_X509_get_key_usage=1"
        "LWS_HAVE_SSL_CTX_EVP_PKEY_new_raw_private_key="
        "LWS_HAVE_SSL_CTX_get0_certificate=1"
        "LWS_HAVE_SSL_get0_alpn_selected=1"
        "LWS_HAVE_SSL_set_alpn_protos=1"
        "LWS_HAVE_EVP_aes_128_cfb8=1"
        "LWS_HAVE_EVP_aes_128_cfb128=1"
        "LWS_HAVE_EVP_aes_192_cfb8=1"
        "LWS_HAVE_EVP_aes_192_cfb128=1"
        "LWS_HAVE_EVP_aes_256_cfb8=1"
        "LWS_HAVE_EVP_aes_256_cfb128=1"
        "LWS_HAVE_EVP_aes_128_xts="
        "LWS_HAVE_EVP_aes_128_ofb=1"
        "LWS_HAVE_EVP_aes_128_ecb=1"
        "LWS_HAVE_EVP_aes_128_ctr=1"
        "LWS_HAVE_RSA_verify_pss_mgf1=1"
        "LWS_HAVE_HMAC_CTX_new=1"
        "LWS_HAVE_SSL_CTX_set_ciphersuites=1"
        "LWS_HAVE_EVP_PKEY_new_raw_private_key=1"
        "LWS_HAVE_SSL_SESSION_set_time=1"
        "LWS_HAVE_SSL_SESSION_up_ref=1"
        "LWS_HAVE_SSL_CTX_set_keylog_callback=1"
        "LWS_HAVE_EC_KEY_new_by_curve_name=1"
        "LWS_HAVE_ECDSA_SIG_set0=1"
        "LWS_HAVE_BN_bn2binpad=1"
        "LWS_HAVE_EVP_aes_128_wrap="
        "LWS_HAVE_EC_POINT_get_affine_coordinates=1"
        "LWS_HAVE_SSL_CTX_load_verify_file="
        "LWS_HAVE_SSL_CTX_load_verify_dir="
        "LWS_HAVE_TLS_CLIENT_METHOD=1"
        "LWS_HAVE_TLSV1_2_CLIENT_METHOD=1")
    if (RADAPTER_FETCHED_SSL)
        set(LWS_WITH_AWSLC ON CACHE BOOL "" FORCE)
        set(LWS_WITH_BORINGSSL OFF CACHE BOOL "" FORCE)
        set(LWS_OPENSSL_LIBRARIES "ssl;crypto" CACHE STRING "" FORCE)
        set(LWS_OPENSSL_INCLUDE_DIRS "${RADAPTER_FETCHED_SSL_INCLUDE_DIR}" CACHE PATH "" FORCE)
        set(_lws_forced_probes)
        foreach(_lws_probe IN LISTS _lws_awslc_probes)
            string(REPLACE "=" ";" _lws_kv "${_lws_probe}")
            list(GET _lws_kv 0 _lws_key)
            list(GET _lws_kv 1 _lws_value)
            set(${_lws_key} "${_lws_value}" CACHE INTERNAL "" FORCE)
            list(APPEND _lws_forced_probes "${_lws_key}")
        endforeach()
        set(RADAPTER_LWS_FORCED_PROBES "${_lws_forced_probes}" CACHE INTERNAL "")
    elseif (DEFINED CACHE{RADAPTER_LWS_FORCED_PROBES})
        # switching the tree from fetched to system SSL: drop the forced results so
        # lws probes them again
        foreach(_lws_key IN LISTS RADAPTER_LWS_FORCED_PROBES)
            unset(${_lws_key} CACHE)
        endforeach()
        unset(RADAPTER_LWS_FORCED_PROBES CACHE)
    endif()
    set(LWS_WITHOUT_CLIENT OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_EXPORT_LWSTARGETS OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_SECURE_STREAMS OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_HTTP2 OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_UPNG OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_JPEG OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_DLO OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_LIBUV ON CACHE BOOL "" FORCE)
    set(LWS_IPV6 ON CACHE BOOL "" FORCE)
    # lws passes LWS_LIBUV_LIBRARIES straight to target_link_libraries, so for a fetched
    # uv it carries the target name (uv_a), for a system one the pkg-config library path
    set(LWS_LIBUV_INCLUDE_DIRS "${RADAPTER_UV_INCLUDES}" CACHE PATH "" FORCE)
    set(LWS_LIBUV_LIBRARIES "${RADAPTER_UV_LIBRARIES}" CACHE PATH "" FORCE)
    # lws also falls back to find_path/find_library and caches the NOTFOUND result;
    # keep the resolved values there too so a stale cache cannot break the configure
    set(LIBUV_INCLUDE_DIRS "${RADAPTER_UV_INCLUDES}" CACHE PATH "" FORCE)
    set(LIBUV_LIBRARIES "${RADAPTER_UV_LIBRARIES}" CACHE PATH "" FORCE)
    CPMAddPackage(NAME libwebsockets
        GITHUB_REPOSITORY warmcat/libwebsockets
        GIT_TAG v4.5.8
        GIT_SHALLOW YES
        EXCLUDE_FROM_ALL YES
    )
    # lws forces /WX on MSVC regardless of DISABLE_WERROR, and aws-lc deprecates the
    # OpenSSL 1.1 calls it still makes
    if (MSVC AND TARGET websockets)
        target_compile_options(websockets PRIVATE /wd4996)
    endif()
    # Not in CPM's PATCHES: the source-cache key is derived from the package
    # arguments, so PATCHES would invalidate an existing cache copy. The patch
    # keeps the process-wide OpenSSL initialized when the last lws context goes
    # away (OPENSSL_cleanup() breaks TLS for every later context, and for curl).
    # Only the fetched copy is patched: a system libwebsockets built with
    # LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT still cleans OpenSSL up.
    file(READ "${libwebsockets_SOURCE_DIR}/lib/tls/openssl/openssl-tls.c" _lws_tls_src)
    if (NOT _lws_tls_src MATCHES "SSL library cleanup skipped")
        set(_lws_patch "${CMAKE_CURRENT_LIST_DIR}/libwebsockets-ssl-cleanup.patch")
        if (NOT PATCH_EXECUTABLE)
            find_program(PATCH_EXECUTABLE patch)
        endif()
        if (PATCH_EXECUTABLE)
            execute_process(
                COMMAND "${PATCH_EXECUTABLE}" -p1 -s -i "${_lws_patch}"
                WORKING_DIRECTORY "${libwebsockets_SOURCE_DIR}"
                RESULT_VARIABLE _lws_patch_rc)
        else()
            find_package(Git REQUIRED)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" apply "${_lws_patch}"
                WORKING_DIRECTORY "${libwebsockets_SOURCE_DIR}"
                RESULT_VARIABLE _lws_patch_rc)
        endif()
        if (NOT _lws_patch_rc EQUAL 0)
            message(FATAL_ERROR "radapter: failed to patch libwebsockets (${_lws_patch_rc})")
        endif()
    endif()
    radapter_alias(websockets websockets)
    message(STATUS "radapter: websockets <- fetched")
endif()

if (RADAPTER_MIMALLOC)
    set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_STATIC OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_OBJECT ON CACHE BOOL "" FORCE)
    set(MI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(MI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(MI_INSTALL_TOPLEVEL ON CACHE BOOL "" FORCE)
    CPMAddPackage(NAME mimalloc
        GITHUB_REPOSITORY microsoft/mimalloc
        GIT_TAG v3.1.5
        GIT_SHALLOW YES)
    # An object library wrapped in an INTERFACE library does not propagate its
    # objects to the consumer's link line; alias it so the objects are linked.
    add_library(radapter::mimalloc ALIAS mimalloc-obj)
    message(STATUS "radapter: mimalloc <- fetched")
endif()

if (RADAPTER_PREFER_SYSTEM_LIBS)
    find_package(lightmodbus CONFIG QUIET)
endif()
if (TARGET lightmodbus::lightmodbus)
    radapter_alias(lightmodbus lightmodbus::lightmodbus)
    message(STATUS "radapter: lightmodbus <- system")
else()
    CPMAddPackage(NAME lightmodbus
        GITHUB_REPOSITORY Jacajack/liblightmodbus
        GIT_TAG v3.0-2
        GIT_SHALLOW YES
        DOWNLOAD_ONLY YES
    )
    add_library(lightmodbus_iface INTERFACE)
    target_include_directories(lightmodbus_iface SYSTEM INTERFACE ${lightmodbus_SOURCE_DIR}/include)
    if (MSVC)
        # the headers default to GNU attributes MSVC does not know
        target_compile_definitions(lightmodbus_iface INTERFACE
            "LIGHTMODBUS_WARN_UNUSED="
            "LIGHTMODBUS_ALWAYS_INLINE=__forceinline")
    endif()
    radapter_alias(lightmodbus lightmodbus_iface)
    message(STATUS "radapter: lightmodbus <- fetched")
endif()

# MQTT client: libmosquitto built from the mosquitto sources (the broker is a
# separate daemon, not a library, so only the client half is compiled here).
# A minimal static target like llhttp: upstream's CMake needs CMake >= 3.24,
# requires cJSON and builds samples/apps/clients we do not use, and its client
# library pulls cJSON only through a header.
radapter_system_dep(mosquitto libmosquitto)
if (NOT TARGET radapter::mqtt)
    CPMAddPackage(NAME mosquitto
        URL https://mosquitto.org/files/source/mosquitto-2.1.4.tar.gz
        URL_HASH SHA256=ca30b26ccd3041c0e11fc407fe4f2e62bc445e8d8dea94a083cc60c09bd5ea30
        DOWNLOAD_ONLY YES
        PATCHES
            ./mosquitto-client.patch
    )
    file(GLOB RADAPTER_MOSQ_LIB_SRC CONFIGURE_DEPENDS "${mosquitto_SOURCE_DIR}/lib/*.c")
    add_library(radapter_mosquitto STATIC
        ${RADAPTER_MOSQ_LIB_SRC}
        ${mosquitto_SOURCE_DIR}/libcommon/file_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/memory_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/mqtt_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/property_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/random_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/strings_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/time_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/topic_common.c
        ${mosquitto_SOURCE_DIR}/libcommon/utf8_common.c
    )
    target_include_directories(radapter_mosquitto
        SYSTEM PUBLIC "${mosquitto_SOURCE_DIR}/include"
        PRIVATE
            "${mosquitto_SOURCE_DIR}"
            "${mosquitto_SOURCE_DIR}/lib"
            "${mosquitto_SOURCE_DIR}/libcommon"
            "${mosquitto_SOURCE_DIR}/deps"
    )
    target_compile_definitions(radapter_mosquitto PRIVATE
        WITH_TLS
        WITH_UNIX_SOCKETS
        OPENSSL_API_COMPAT=0x10100000L
    )
    # a static libmosquitto linked into the SDK: the headers must not declare
    # dllimport on WIN32 or the definitions and the SDK's call sites break
    target_compile_definitions(radapter_mosquitto PUBLIC LIBMOSQUITTO_STATIC)
    if (RADAPTER_FETCHED_SSL)
        # the fetched AWS-LC has no OpenSSL UI API (mosquitto uses it only for
        # engine-loaded keys, which are compiled out with OPENSSL_NO_ENGINE)
        target_compile_definitions(radapter_mosquitto PRIVATE OPENSSL_NO_UI)
    endif()
    target_link_libraries(radapter_mosquitto PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    if (MSVC)
        target_compile_options(radapter_mosquitto PRIVATE /w)
    else()
        target_compile_options(radapter_mosquitto PRIVATE -w)
    endif()
    radapter_alias(mqtt radapter_mosquitto)
    message(STATUS "radapter: mqtt <- fetched (mosquitto 2.1.4)")
endif()

# MQTT broker: async_mqtt is a sans-I/O protocol state machine (header-only,
# asio buffers only — no sockets, no timers), driven from the MqttServer worker.
CPMAddPackage(NAME async_mqtt
    GITHUB_REPOSITORY redboltz/async_mqtt
    GIT_TAG 10.3.1
    GIT_SHALLOW YES
    DOWNLOAD_ONLY YES
)
add_library(async_mqtt_iface INTERFACE)
target_include_directories(async_mqtt_iface SYSTEM INTERFACE "${async_mqtt_SOURCE_DIR}/include")
radapter_alias(async_mqtt async_mqtt_iface)
message(STATUS "radapter: async_mqtt <- fetched (10.3.1)")

# The fetched third-party code is ~60% of the build's CPU time, and at -O3 its
# big C units dominate the wall time (sqlite3.c ~11 s, aws-lc's bcm.c ~8 s).
# RADAPTER_DEPS_O1 compiles it at -O1 in release builds: those units shrink by
# ~25% and the engine benchmarks show no difference (measured on the full
# suite). Lua's VM and the allocator keep the build's own level, and system
# libraries are never touched.
function(_radapter_lower_dep_opt dir)
    get_property(_targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t IN LISTS _targets)
        if (_t IN_LIST _radapter_keep_opt_level)
            continue()
        endif()
        get_target_property(_type ${_t} TYPE)
        if (_type STREQUAL "INTERFACE_LIBRARY" OR _type STREQUAL "UTILITY")
            continue()
        endif()
        target_compile_options(${_t} PRIVATE
            $<$<CONFIG:Release>:-O1>
            $<$<CONFIG:RelWithDebInfo>:-O1>)
    endforeach()
    get_property(_subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(_s IN LISTS _subdirs)
        _radapter_lower_dep_opt("${_s}")
    endforeach()
endfunction()

if (RADAPTER_DEPS_O1 AND NOT MSVC)
    set(_radapter_keep_opt_level radapter-lua radapter-luac mimalloc-obj)
    # this directory and the CPM packages it adds (SUBDIRECTORIES lists source dirs)
    _radapter_lower_dep_opt("${CMAKE_CURRENT_SOURCE_DIR}")
    # aws-lc is fetched by deps/Ssl.cmake from the project root, so it is not a
    # subdirectory of this one
    if (DEFINED small_aws_lc_SOURCE_DIR AND NOT small_aws_lc_SOURCE_DIR STREQUAL "")
        _radapter_lower_dep_opt("${small_aws_lc_SOURCE_DIR}")
    endif()
    message(STATUS "radapter: third-party dependencies compile at -O1 in release builds")
endif()
