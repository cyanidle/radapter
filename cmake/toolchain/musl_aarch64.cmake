# Cross toolchain: Linux aarch64, fully static musl (RADAPTER_MUSL=ON).
#
# The host clang compiles for aarch64-linux-musl; deps/StaticRuntime.cmake
# builds the musl sysroot, imports the Alpine libstdc++/libgcc for the target
# and builds LuaJIT. No gcc cross toolchain is needed.
#
# Host tools needed: clang/clang++ (override with -DCMAKE_C_COMPILER /
# -DCMAKE_CXX_COMPILER), lld (ld.lld in PATH), linux-libc-dev-arm64-cross
# (the target kernel UAPI headers).

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER clang CACHE FILEPATH "C compiler")
set(CMAKE_CXX_COMPILER clang++ CACHE FILEPATH "C++ compiler")
set(CMAKE_ASM_COMPILER ${CMAKE_C_COMPILER})
set(CMAKE_C_COMPILER_TARGET aarch64-linux-musl)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-musl)
set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-musl)

set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "-fuse-ld=lld")

# The musl sysroot does not exist yet at project() time (deps/StaticRuntime.cmake
# builds it during configure), so the initial compiler check must not link;
# StaticRuntime restores EXECUTABLE once the sysroot and runtime flags are ready.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
