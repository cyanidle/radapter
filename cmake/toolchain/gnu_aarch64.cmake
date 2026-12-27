# Cross toolchain: Linux aarch64 against a glibc sysroot (RADAPTER_SYSROOT env or cache var).
# The compiler is passed by the caller: clang with CMAKE_*_COMPILER_TARGET or
# aarch64-linux-gnu-gcc. The sysroot carries the target headers and libraries.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if (NOT RADAPTER_SYSROOT AND DEFINED ENV{RADAPTER_SYSROOT})
    set(RADAPTER_SYSROOT "$ENV{RADAPTER_SYSROOT}")
endif()
if (NOT RADAPTER_SYSROOT)
    message(FATAL_ERROR "gnu_aarch64 toolchain: set RADAPTER_SYSROOT (cache var or env)")
endif()
set(CMAKE_SYSROOT "${RADAPTER_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH "${RADAPTER_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

if (NOT DEFINED CMAKE_C_COMPILER_TARGET)
    set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
endif()
if (NOT DEFINED CMAKE_CXX_COMPILER_TARGET)
    set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
endif()
# CMake assembles .S files with the C compiler; clang needs the target too
set(CMAKE_ASM_COMPILER ${CMAKE_C_COMPILER})
if (NOT DEFINED CMAKE_ASM_COMPILER_TARGET)
    set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-gnu)
endif()

if (CMAKE_C_COMPILER MATCHES "clang")
    set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
    set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
    set(CMAKE_MODULE_LINKER_FLAGS_INIT "-fuse-ld=lld")
endif()

set(ENV{PKG_CONFIG_SYSROOT_DIR} "${RADAPTER_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR}
    "${RADAPTER_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:${RADAPTER_SYSROOT}/usr/share/pkgconfig")
