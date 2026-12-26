# In fetched mode the TLS stack is small-aws-lc, already aliased as
# OpenSSL::SSL / OpenSSL::Crypto by cmake/Ssl.cmake — consumers that call
# find_package(OpenSSL) (hiredis, curl) get the in-tree build instead of the
# system one. Otherwise the stock FindOpenSSL is used.
if (RADAPTER_FETCHED_SSL)
    set(OpenSSL_FOUND TRUE)
    set(OPENSSL_FOUND TRUE)
    set(OPENSSL_VERSION "1.1.1")
    set(OPENSSL_INCLUDE_DIR "${RADAPTER_FETCHED_SSL_INCLUDE_DIR}")
    set(OPENSSL_INCLUDE_DIRS "${RADAPTER_FETCHED_SSL_INCLUDE_DIR}")
    set(OPENSSL_LIBRARIES OpenSSL::SSL OpenSSL::Crypto)
    set(OPENSSL_SSL_LIBRARY OpenSSL::SSL)
    set(OPENSSL_CRYPTO_LIBRARY OpenSSL::Crypto)
    return()
endif()
include("${CMAKE_ROOT}/Modules/FindOpenSSL.cmake")
