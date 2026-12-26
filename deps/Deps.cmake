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
    )
    radapter_alias(zstd libzstd_static)
    message(STATUS "radapter: zstd <- fetched")
endif()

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
    radapter_alias(sqlite3 sqlite3_static)
    message(STATUS "radapter: sqlite3 <- fetched")
endif()

find_package(PostgreSQL REQUIRED)
radapter_alias(pq PostgreSQL::PostgreSQL)
message(STATUS "radapter: pq <- system (${PostgreSQL_VERSION_STRING})")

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
    CPMAddPackage(NAME curl
        GITHUB_REPOSITORY curl/curl
        GIT_TAG curl-8_24_0
        GIT_SHALLOW YES
        OPTIONS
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
    set(_lws_awslc_missing_probes
        EVP_aes_128_wrap EVP_aes_128_xts SSL_CTX_EVP_PKEY_new_raw_private_key
        SSL_CTX_load_verify_dir SSL_CTX_load_verify_file)
    if (RADAPTER_FETCHED_SSL)
        set(LWS_WITH_AWSLC ON CACHE BOOL "" FORCE)
        set(LWS_WITH_BORINGSSL OFF CACHE BOOL "" FORCE)
        set(LWS_OPENSSL_LIBRARIES "ssl;crypto" CACHE STRING "" FORCE)
        set(LWS_OPENSSL_INCLUDE_DIRS "${RADAPTER_FETCHED_SSL_INCLUDE_DIR}" CACHE PATH "" FORCE)
        # lws probes by linking, which at configure time resolves the host's OpenSSL:
        # these APIs aws-lc lacks would be reported present and then fail the build
        foreach(_lws_probe IN LISTS _lws_awslc_missing_probes)
            set(LWS_HAVE_${_lws_probe} "" CACHE INTERNAL "" FORCE)
        endforeach()
    else()
        # switching the tree from fetched to system SSL: drop the forced results so
        # lws probes them again
        foreach(_lws_probe IN LISTS _lws_awslc_missing_probes)
            if (DEFINED LWS_HAVE_${_lws_probe} AND "${LWS_HAVE_${_lws_probe}}" STREQUAL "")
                unset(LWS_HAVE_${_lws_probe} CACHE)
            endif()
        endforeach()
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
    )
    radapter_alias(websockets websockets)
    message(STATUS "radapter: websockets <- fetched")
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
    radapter_alias(lightmodbus lightmodbus_iface)
    message(STATUS "radapter: lightmodbus <- fetched")
endif()
