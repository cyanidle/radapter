# TLS stack. A slim AWS-LC (https://github.com/kelbon/small-aws-lc) is fetched and
# built in-tree unless the system OpenSSL is found (always in
# RADAPTER_PREFER_SYSTEM_LIBS mode) or the superproject already provided
# OpenSSL::SSL / OpenSSL::Crypto. Both backends expose those two targets, so
# hiredis, curl and libwebsockets need no per-backend branch, and radapter::ssl /
# radapter::crypto for the SDK.
set(radapter_use_fetched_ssl OFF)
set(RADAPTER_FETCHED_SSL OFF)
if (TARGET OpenSSL::SSL AND TARGET OpenSSL::Crypto)
    message(STATUS "radapter: ssl <- OpenSSL::SSL/OpenSSL::Crypto already provided")
elseif (RADAPTER_PREFER_SYSTEM_LIBS)
    find_package(OpenSSL QUIET)
    if (TARGET OpenSSL::SSL AND TARGET OpenSSL::Crypto)
        message(STATUS "radapter: ssl <- system (OpenSSL ${OPENSSL_VERSION})")
    else()
        set(radapter_use_fetched_ssl ON)
    endif()
else()
    set(radapter_use_fetched_ssl ON)
endif()

if (radapter_use_fetched_ssl)
    # aws-lc assembles x64 on Windows through nasm; without it fall back to its
    # portable C implementations instead of failing the configure
    if (WIN32)
        find_program(RADAPTER_NASM_EXECUTABLE nasm)
        if (NOT RADAPTER_NASM_EXECUTABLE)
            set(OPENSSL_NO_ASM ON CACHE BOOL "fetched TLS stack without assembly" FORCE)
        endif()
    endif()
    # aws-lc reads the cache-level ENABLE_CLANG_TIDY and points clang-tidy at a .clang-tidy
    # the slim tree does not ship
    set(ENABLE_CLANG_TIDY OFF)
    CPMAddPackage(NAME small_aws_lc
        GITHUB_REPOSITORY kelbon/small-aws-lc
        GIT_TAG v5.12.0-3
        GIT_SHALLOW YES
        OPTIONS
            "BUILD_TESTING OFF"
            "BUILD_TOOL OFF"
            "DISABLE_GO ON"
            "DISABLE_PERL ON"
            "ENABLE_SOURCE_MODIFICATION OFF"
        PATCHES
            ./small-aws-lc-wincrypt.patch
    )
    # Imported targets reject include paths that do not exist yet; aws-lc only creates
    # this one when its prefix-symbols target runs (we build without a prefix).
    file(MAKE_DIRECTORY ${small_aws_lc_BINARY_DIR}/symbol_prefix_include)
    # Imported wrappers rather than aliases: consumers export their own targets and
    # an export must not pull in the in-tree aws-lc targets.
    add_library(radapter_awslc_ssl INTERFACE)
    target_link_libraries(radapter_awslc_ssl INTERFACE ssl)
    add_library(OpenSSL::SSL INTERFACE IMPORTED GLOBAL)
    set_property(TARGET OpenSSL::SSL PROPERTY INTERFACE_LINK_LIBRARIES radapter_awslc_ssl)
    set_property(TARGET OpenSSL::SSL PROPERTY INTERFACE_INCLUDE_DIRECTORIES ${small_aws_lc_SOURCE_DIR}/include)

    add_library(radapter_awslc_crypto INTERFACE)
    target_link_libraries(radapter_awslc_crypto INTERFACE crypto)
    add_library(OpenSSL::Crypto INTERFACE IMPORTED GLOBAL)
    set_property(TARGET OpenSSL::Crypto PROPERTY INTERFACE_LINK_LIBRARIES radapter_awslc_crypto)
    set_property(TARGET OpenSSL::Crypto PROPERTY INTERFACE_INCLUDE_DIRECTORIES ${small_aws_lc_SOURCE_DIR}/include)

    set(RADAPTER_FETCHED_SSL ON)
    set(RADAPTER_FETCHED_SSL_INCLUDE_DIR ${small_aws_lc_SOURCE_DIR}/include)
    # curl's backend probe would otherwise try to link the not-yet-built libs
    set(HAVE_AWSLC 1)
    set(OPENSSL_FOUND TRUE)
    set(OPENSSL_VERSION "1.1.1")
    # find_package(OpenSSL) in a dependency (hiredis, curl) must resolve to the
    # targets above; a package manager's OpenSSL config (conan) would take
    # priority in config mode and extend those targets with its own libraries.
    set(_ssl_config_dir ${CMAKE_BINARY_DIR}/_deps/openssl-config)
    file(MAKE_DIRECTORY ${_ssl_config_dir})
    file(WRITE ${_ssl_config_dir}/OpenSSLConfig.cmake
"set(OpenSSL_FOUND TRUE)
set(OPENSSL_FOUND TRUE)
set(OpenSSL_VERSION \"${OPENSSL_VERSION}\")
set(OPENSSL_VERSION \"${OPENSSL_VERSION}\")
set(OpenSSL_INCLUDE_DIR \"${small_aws_lc_SOURCE_DIR}/include\")
set(OPENSSL_INCLUDE_DIR \"${small_aws_lc_SOURCE_DIR}/include\")
set(OPENSSL_LIBRARIES OpenSSL::SSL OpenSSL::Crypto)
set(OPENSSL_SSL_LIBRARY OpenSSL::SSL)
set(OPENSSL_CRYPTO_LIBRARY OpenSSL::Crypto)
# conan's Qt config names the package target of its own OpenSSL build; that
# Qt carries OpenSSL inside its DLLs, so an empty target satisfies the link
# interface without pulling in a second OpenSSL.
if (NOT TARGET openssl::openssl)
    add_library(openssl::openssl INTERFACE IMPORTED GLOBAL)
endif()
")
    set(OpenSSL_DIR ${_ssl_config_dir})
    message(STATUS "radapter: ssl <- fetched (small-aws-lc)")
endif()

add_library(radapter_ssl INTERFACE)
target_link_libraries(radapter_ssl INTERFACE OpenSSL::SSL)
add_library(radapter::ssl ALIAS radapter_ssl)

add_library(radapter_crypto INTERFACE)
target_link_libraries(radapter_crypto INTERFACE OpenSSL::Crypto)
add_library(radapter::crypto ALIAS radapter_crypto)
