# Fully static runtimes, fetched from source and built as part of the build:
#
#   RADAPTER_MUSL           target musl libc (built from musl sources into a
#                           sysroot) and link a fully static executable. C++
#                           is linked statically against a libc++ built from
#                           LLVM sources for musl: a musl build cannot use the
#                           system libstdc++. Requires Clang.
#   RADAPTER_PLUGINS_WITH_SOLO
#                           only with RADAPTER_MUSL: route dlopen/dlsym through
#                           the solo ELF loader (https://github.com/pg83/solo).
#                           Qt is a glibc library and can only be loaded at
#                           runtime through solo, so a GUI musl build needs it.
#
# The system Qt is linked against libstdc++/glibc and cannot be linked into a
# static binary; a GUI musl build loads it through solo as a runtime plugin.
#
# The sources are fetched at configure time (CPM); compiling musl, libc++ and
# LuaJIT runs as custom commands in the build graph. Every other target gets
# an order-only dependency on `radapter_runtime_build` (see
# radapter_add_runtime_dependencies, called at the end of the top-level
# CMakeLists.txt), so a parallel build cannot compile anything before its
# libc / C++ runtime headers exist.

set(RADAPTER_DEPS_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(RADAPTER_MUSL_VERSION "1.2.6")
set(RADAPTER_MUSL_SHA256 "d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a")
set(RADAPTER_LLVM_VERSION "21.1.8")
set(RADAPTER_LLVM_SHA256 "4633a23617fa31a3ea51242586ea7fb1da7140e426bd62fc164261fe036aa142")
set(RADAPTER_LUAJIT_COMMIT "b82d612fe6d4d9901e63cb9fb9d7ddd201b03180")
set(RADAPTER_LUAJIT_SHA256 "f3d3ac2702e8fac5e7db30d8ac8092e5180113f769d6f5ae0ac88d1f79c2ae9e")
set(RADAPTER_SOLO_COMMIT "a3488c55c029daea5daeba5904959e35c423cd51")
set(RADAPTER_SOLO_SHA256 "86a0d0d1754ec6b3c42d91e68773f4ce31e47dd7033ebe8a7f9020e799cb1e63")

set(RADAPTER_MUSL_TARBALL "" CACHE FILEPATH
    "Local musl source tarball; when empty it is downloaded")
set(RADAPTER_MUSL_UAPI_DIR "" CACHE PATH
    "Target Linux UAPI header dir for a RADAPTER_MUSL cross build; empty = autodetect")

# musl.libc.org is sometimes slow to reach; the Debian pool copy of the same
# upstream tarball (identical SHA256) is the fallback.
set(RADAPTER_MUSL_FALLBACK_URL
    "https://deb.debian.org/debian/pool/main/m/musl/musl_${RADAPTER_MUSL_VERSION}.orig.tar.gz")

set(RADAPTER_RUNTIME_DIR "${CMAKE_BINARY_DIR}/_deps/runtime")

include(ProcessorCount)
ProcessorCount(RADAPTER_RT_JOBS)
if (RADAPTER_RT_JOBS EQUAL 0)
    set(RADAPTER_RT_JOBS 1)
endif()
find_program(RADAPTER_MAKE_EXE NAMES make gmake)
if (NOT RADAPTER_MAKE_EXE)
    message(FATAL_ERROR "radapter: make is required for the static runtime build")
endif()

function(radapter_exec workdir)
    string(REPLACE ";" " " _shown "${ARGN}")
    message(STATUS "radapter: ${_shown}")
    execute_process(COMMAND ${ARGN}
        WORKING_DIRECTORY "${workdir}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if (NOT rc EQUAL 0)
        message(FATAL_ERROR "radapter: command failed (${rc}): ${_shown}\n${out}\n${err}")
    endif()
endfunction()

function(radapter_fetch_musl out_tarball)
    if (RADAPTER_MUSL_TARBALL)
        file(SHA256 "${RADAPTER_MUSL_TARBALL}" actual)
        if (NOT actual STREQUAL RADAPTER_MUSL_SHA256)
            message(FATAL_ERROR "RADAPTER_MUSL_TARBALL=${RADAPTER_MUSL_TARBALL} has SHA256 "
                "${actual}, expected ${RADAPTER_MUSL_SHA256}")
        endif()
        configure_file("${RADAPTER_MUSL_TARBALL}" "${out_tarball}" COPYONLY)
        return()
    endif()
    set(urls
        "https://musl.libc.org/releases/musl-${RADAPTER_MUSL_VERSION}.tar.gz"
        "${RADAPTER_MUSL_FALLBACK_URL}")
    foreach(url IN LISTS urls)
        message(STATUS "radapter: downloading musl ${RADAPTER_MUSL_VERSION} from ${url}")
        file(DOWNLOAD "${url}" "${out_tarball}.part"
            EXPECTED_HASH SHA256=${RADAPTER_MUSL_SHA256}
            TIMEOUT 300 INACTIVITY_TIMEOUT 30 STATUS dl_status LOG dl_log)
        list(GET dl_status 0 dl_code)
        if (dl_code EQUAL 0)
            file(RENAME "${out_tarball}.part" "${out_tarball}")
            return()
        endif()
        message(STATUS "radapter: download failed: ${dl_log}")
        file(REMOVE "${out_tarball}.part")
    endforeach()
    message(FATAL_ERROR "radapter: could not download musl ${RADAPTER_MUSL_VERSION}; "
        "pass -DRADAPTER_MUSL_TARBALL=<path to musl-${RADAPTER_MUSL_VERSION}.tar.gz>")
endfunction()

function(radapter_musl_triple out_triple out_arch)
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" proc)
    if (proc MATCHES "^(x86_64|amd64)$")
        set(${out_triple} "x86_64-linux-musl" PARENT_SCOPE)
        set(${out_arch} "x86_64" PARENT_SCOPE)
    elseif (proc MATCHES "^(aarch64|arm64)$")
        set(${out_triple} "aarch64-linux-musl" PARENT_SCOPE)
        set(${out_arch} "aarch64" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "RADAPTER_MUSL: unsupported processor '${CMAKE_SYSTEM_PROCESSOR}'")
    endif()
endfunction()

# Builds musl into a sysroot. Unlike libc++ and LuaJIT this happens at
# configure time: dependency feature probes (check_type_size, symbol checks,
# try_run) link real target executables, so a linkable musl libc has to exist
# before the dependency subprojects are configured. musl itself is small and
# builds in seconds; libc++ and LuaJIT compile in the build graph.
#
# Kernel UAPI headers are not part of musl; they come from linux-libc-dev
# (header-only and independent of the C library). A cross build needs the
# target's copy (linux-libc-dev-<arch>-cross).
function(radapter_build_musl out_sysroot out_source out_obj triple arch cross)
    set(rt "${RADAPTER_RUNTIME_DIR}")
    set(tarball "${rt}/musl-${RADAPTER_MUSL_VERSION}.tar.gz")
    set(extract "${rt}/musl-extract")
    set(source "${extract}/musl-${RADAPTER_MUSL_VERSION}")
    set(sysroot "${rt}/musl-sysroot")

    if (NOT EXISTS "${tarball}")
        file(MAKE_DIRECTORY "${rt}")
        radapter_fetch_musl("${tarball}")
    endif()

    if (NOT EXISTS "${sysroot}/usr/lib/libc.a" OR NOT EXISTS "${sysroot}/usr/include/linux/futex.h")
        if (NOT EXISTS "${source}/config.mak")
            file(MAKE_DIRECTORY "${extract}")
            radapter_exec("${extract}" ${CMAKE_COMMAND} -E tar xzf "${tarball}")
            # glibc-compiled objects (loaded through solo) read pthread_self()
            # inlined from the TCB at offset 0x10; mirror that slot in musl
            radapter_exec("${source}" patch -p1 -s -i "${RADAPTER_DEPS_DIR}/musl-glibc-self.patch")
            if (cross)
                radapter_exec("${source}" ${CMAKE_COMMAND} -E env
                    "CC=${CMAKE_C_COMPILER} --target=${triple}"
                    "AR=${CMAKE_AR}"
                    "RANLIB=${CMAKE_RANLIB}"
                    ./configure "--target=${triple}"
                        "--build=${CMAKE_HOST_SYSTEM_PROCESSOR}-linux-gnu"
                        --prefix=/usr --disable-shared --enable-static)
            else()
                radapter_exec("${source}" ${CMAKE_COMMAND} -E env "CC=${CMAKE_C_COMPILER}"
                    ./configure --prefix=/usr --disable-shared --enable-static)
            endif()
        endif()
        radapter_exec("${source}" "${RADAPTER_MAKE_EXE}" -s -j${RADAPTER_RT_JOBS})
        radapter_exec("${source}" "${RADAPTER_MAKE_EXE}" -s "DESTDIR=${sysroot}" install)

        if (cross)
            set(uapi_dir "${RADAPTER_MUSL_UAPI_DIR}")
            if (NOT uapi_dir)
                foreach (cand "/usr/${arch}-linux-gnu/include" "/usr/include/${arch}-linux-gnu")
                    if (EXISTS "${cand}/asm")
                        set(uapi_dir "${cand}")
                        break()
                    endif()
                endforeach()
            endif()
            if (NOT uapi_dir)
                message(FATAL_ERROR "RADAPTER_MUSL cross build needs the ${arch} Linux UAPI headers "
                    "(install linux-libc-dev-${arch}-cross or set RADAPTER_MUSL_UAPI_DIR)")
            endif()
            foreach (dir asm asm-generic cxl drm fwctl linux misc mtd rdma regulator scsi sound video xen)
                if (EXISTS "${uapi_dir}/${dir}")
                    file(COPY "${uapi_dir}/${dir}/" DESTINATION "${sysroot}/usr/include/${dir}")
                endif()
            endforeach()
        else()
            set(asm_dir "")
            if (EXISTS "/usr/include/${CMAKE_LIBRARY_ARCHITECTURE}/asm")
                set(asm_dir "/usr/include/${CMAKE_LIBRARY_ARCHITECTURE}/asm")
            elseif (EXISTS "/usr/include/asm")
                set(asm_dir "/usr/include/asm")
            endif()
            if (NOT asm_dir OR NOT EXISTS "/usr/include/linux/futex.h")
                message(FATAL_ERROR "RADAPTER_MUSL needs the Linux UAPI headers (install linux-libc-dev)")
            endif()
            foreach (dir asm-generic cxl drm fwctl linux misc mtd rdma regulator scsi sound video xen)
                if (EXISTS "/usr/include/${dir}")
                    file(COPY "/usr/include/${dir}/" DESTINATION "${sysroot}/usr/include/${dir}")
                endif()
            endforeach()
            file(COPY "${asm_dir}/" DESTINATION "${sysroot}/usr/include/asm")
        endif()
    endif()

    set(${out_sysroot} "${sysroot}" PARENT_SCOPE)
    set(${out_source} "${source}" PARENT_SCOPE)
    set(${out_obj} "${source}/obj" PARENT_SCOPE)
endfunction()

# compiler-rt builtins (libclang_rt.builtins-<arch>.a, crtbegin/crtend) for a
# cross target, so a cross musl build needs no gcc cross toolchain. The files
# are placed in a private clang resource dir (with the builtin headers
# symlinked from the real one) that the target flags point clang at.
#
# Like musl, this runs at configure time: the dependency probes link real
# target executables and clang looks for the crt objects and builtins there.
function(radapter_build_builtins llvm rt triple arch sysroot out_resource)
    set(b "${rt}/builtins")
    set(res "${rt}/clang-resource")
    file(MAKE_DIRECTORY "${res}/lib/linux")
    execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-resource-dir
        OUTPUT_VARIABLE _resdir OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _resrc)
    if (NOT _resrc EQUAL 0 OR NOT EXISTS "${_resdir}/include")
        message(FATAL_ERROR "RADAPTER_MUSL cross build: cannot locate the clang resource dir "
            "of ${CMAKE_C_COMPILER} ('-print-resource-dir')")
    endif()
    if (NOT EXISTS "${res}/include")
        file(CREATE_LINK "${_resdir}/include" "${res}/include" SYMBOLIC)
    endif()
    set(out_archive "${b}/lib/linux/libclang_rt.builtins-${arch}.a")
    if (NOT EXISTS "${out_archive}"
            OR NOT EXISTS "${res}/lib/linux/clang_rt.crtbegin-${arch}.o")
        if (NOT EXISTS "${b}/CMakeCache.txt")
            radapter_exec("${rt}" ${CMAKE_COMMAND} -G "${CMAKE_GENERATOR}"
                -S "${llvm}/compiler-rt/lib/builtins" -B "${b}"
                "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                -DCMAKE_BUILD_TYPE=Release
                "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
                "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                "-DCMAKE_ASM_COMPILER=${CMAKE_C_COMPILER}"
                "-DCMAKE_C_COMPILER_TARGET=${triple}"
                "-DCMAKE_CXX_COMPILER_TARGET=${triple}"
                "-DCMAKE_ASM_COMPILER_TARGET=${triple}"
                -DCMAKE_SYSTEM_NAME=Linux "-DCMAKE_SYSTEM_PROCESSOR=${arch}"
                "-DCMAKE_C_FLAGS=--sysroot=${sysroot}"
                "-DCMAKE_CXX_FLAGS=--sysroot=${sysroot}"
                "-DCMAKE_ASM_FLAGS=--sysroot=${sysroot}"
                -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY
                -DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON)
        endif()
        radapter_exec("${rt}" ${CMAKE_COMMAND} --build "${b}"
            --parallel ${RADAPTER_RT_JOBS})
    endif()
    foreach (f "libclang_rt.builtins-${arch}.a" "clang_rt.crtbegin-${arch}.o"
            "clang_rt.crtend-${arch}.o")
        execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${b}/lib/linux/${f}" "${res}/lib/linux/${f}"
            RESULT_VARIABLE rc)
        if (NOT rc EQUAL 0)
            message(FATAL_ERROR "radapter: cannot copy ${f} into ${res}")
        endif()
    endforeach()
    set(${out_resource} "${res}" PARENT_SCOPE)
endfunction()

# Nested CMake projects build libunwind, libc++abi and libc++ as static
# archives for the active compiler target. The nested configure and build run
# in the build graph, not during our configure.
function(radapter_libcxx_commands llvm rt target_flags link_flags musl cross arch out_inc out_libs)
    set(b_unw "${rt}/libunwind")
    set(b_cxx "${rt}/libcxx")
    set(b_abi "${rt}/libcxxabi")
    set(lib_unw "${b_unw}/lib/libunwind.a")
    set(lib_cxx "${b_cxx}/lib/libc++.a")
    set(lib_abi "${b_abi}/lib/libc++abi.a")

    file(MAKE_DIRECTORY "${rt}/libunwind-wrap")
    file(WRITE "${rt}/libunwind-wrap/CMakeLists.txt"
        "cmake_minimum_required(VERSION 3.20)\n"
        "project(radapter_libunwind LANGUAGES C CXX ASM)\n"
        "add_subdirectory(\"${llvm}/libunwind\" libunwind)\n")

    set(common
        -G "${CMAKE_GENERATOR}"
        "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        -DCMAKE_BUILD_TYPE=Release
        "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
        "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_ASM_COMPILER=${CMAKE_C_COMPILER}"
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        "-DCMAKE_C_FLAGS=${target_flags}"
        "-DCMAKE_ASM_FLAGS=${target_flags}"
        "-DCMAKE_EXE_LINKER_FLAGS=${link_flags}")
    # The nested configure's compiler checks must not link executables: with
    # CMake < 4 the try-compile link drops CMAKE_EXE_LINKER_FLAGS (-static), so
    # the musl link pulls in libgcc_s from the host glibc and fails. The target
    # has no libstdc++ yet either. Compile-only checks also cannot detect the
    # symbol below, which musl does not provide.
    list(APPEND common -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY)
    set(cross_lib_checks
        -DLIBCXXABI_HAS_CXA_THREAD_ATEXIT_IMPL=OFF)
    if (cross)
        list(APPEND common -DCMAKE_SYSTEM_NAME=Linux "-DCMAKE_SYSTEM_PROCESSOR=${arch}")
    endif()

    add_custom_command(OUTPUT "${lib_unw}"
        COMMAND ${CMAKE_COMMAND} -S "${rt}/libunwind-wrap" -B "${b_unw}" ${common}
            "-DCMAKE_CXX_FLAGS=${target_flags}"
            -DLIBUNWIND_ENABLE_SHARED=OFF -DLIBUNWIND_ENABLE_STATIC=ON
            -DLIBUNWIND_ENABLE_TESTS=OFF -DLLVM_INCLUDE_TESTS=OFF
            -DLIBUNWIND_HAS_GCC_LIB=OFF -DLIBUNWIND_HAS_GCC_S_LIB=OFF
        COMMAND ${CMAKE_COMMAND} --build "${b_unw}" --parallel ${RADAPTER_RT_JOBS}
        COMMENT "Building libunwind ${RADAPTER_LLVM_VERSION}"
        VERBATIM)

    # libc++abi needs libc++'s generated headers and header tree, so libc++
    # is built first; its own objects need only the ABI headers from source.
    add_custom_command(OUTPUT "${lib_cxx}"
        COMMAND ${CMAKE_COMMAND} -S "${llvm}/libcxx" -B "${b_cxx}" ${common}
            "-DCMAKE_CXX_FLAGS=${target_flags} -I${llvm}/lib -I${llvm}/libcxxabi/include"
            -DLIBCXX_ENABLE_SHARED=OFF -DLIBCXX_ENABLE_STATIC=ON
            -DLLVM_INCLUDE_TESTS=OFF -DLIBCXX_INCLUDE_TESTS=OFF
            -DLIBCXX_INCLUDE_BENCHMARKS=OFF -DLIBCXX_INCLUDE_DOCS=OFF
            -DLIBCXX_CXX_ABI=system-libcxxabi
            "-DLIBCXX_CXX_ABI_INCLUDE_PATHS=${llvm}/libcxxabi/include"
            "-DLIBCXX_CXX_ABI_LIBRARY_PATH=${b_abi}/lib"
            "-DLIBCXX_HAS_MUSL_LIBC=${musl}"
            -DLIBCXX_HAS_GCC_S_LIB=OFF
        COMMAND ${CMAKE_COMMAND} --build "${b_cxx}" --target cxx_static
            --parallel ${RADAPTER_RT_JOBS}
        COMMENT "Building libc++ ${RADAPTER_LLVM_VERSION}"
        VERBATIM)

    add_custom_command(OUTPUT "${lib_abi}"
        COMMAND ${CMAKE_COMMAND} -S "${llvm}/libcxxabi" -B "${b_abi}" ${common}
            "-DCMAKE_CXX_FLAGS=${target_flags} -I${b_cxx}/include/c++/v1 -I${llvm}/libcxxabi/include -I${llvm}/lib"
            -DLIBCXXABI_ENABLE_SHARED=OFF -DLIBCXXABI_ENABLE_STATIC=ON
            -DLIBCXXABI_USE_LLVM_UNWINDER=OFF -DLLVM_INCLUDE_TESTS=OFF
            -DLIBCXXABI_HAS_GCC_LIB=OFF -DLIBCXXABI_HAS_GCC_S_LIB=OFF
            ${cross_lib_checks}
        COMMAND ${CMAKE_COMMAND} --build "${b_abi}" --parallel ${RADAPTER_RT_JOBS}
        DEPENDS "${lib_cxx}"
        COMMENT "Building libc++abi ${RADAPTER_LLVM_VERSION}"
        VERBATIM)

    add_custom_target(radapter_runtime_libcxx DEPENDS "${lib_unw}" "${lib_cxx}" "${lib_abi}")

    set(${out_inc} "${b_cxx}/include/c++/v1;${b_abi}/include/c++/v1" PARENT_SCOPE)
    set(${out_libs} "${lib_cxx};${lib_abi};${lib_unw}" PARENT_SCOPE)
endfunction()

function(radapter_setup_static_runtime)
    if (NOT RADAPTER_MUSL)
        if (RADAPTER_PLUGINS_WITH_SOLO)
            message(FATAL_ERROR "RADAPTER_PLUGINS_WITH_SOLO requires RADAPTER_MUSL=ON "
                "(solo is the ELF loader for a fully static musl binary)")
        endif()
        return()
    endif()
    if (NOT RADAPTER_STATIC)
        message(FATAL_ERROR "RADAPTER_MUSL requires RADAPTER_STATIC=ON "
            "(the executable links the SDK statically)")
    endif()
    if (NOT UNIX OR APPLE)
        message(FATAL_ERROR "RADAPTER_MUSL is Linux-only")
    endif()
    if (NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "RADAPTER_MUSL requires Clang; "
            "configure with -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++")
    endif()
    set(radapter_cross FALSE)
    if (CMAKE_CROSSCOMPILING OR NOT "${CMAKE_HOST_SYSTEM_PROCESSOR}" STREQUAL "${CMAKE_SYSTEM_PROCESSOR}")
        set(radapter_cross TRUE)
    endif()
    # AUTO is resolved later by the Qt probe (to OFF here when solo is absent)
    if (RADAPTER_GUI AND NOT RADAPTER_GUI STREQUAL "AUTO" AND NOT RADAPTER_PLUGINS_WITH_SOLO)
        message(FATAL_ERROR "RADAPTER_GUI with RADAPTER_MUSL requires "
            "RADAPTER_PLUGINS_WITH_SOLO=ON (Qt is linked against libstdc++ and glibc, "
            "so it can only be loaded at runtime through solo)")
    endif()
    if (RADAPTER_PREFER_SYSTEM_LIBS)
        message(FATAL_ERROR "RADAPTER_MUSL cannot use system libraries (they use the system glibc); "
            "pass -DRADAPTER_PREFER_SYSTEM_LIBS=OFF")
    endif()
    if (RADAPTER_ROS2)
        message(FATAL_ERROR "RADAPTER_MUSL cannot build the ROS2 plugin")
    endif()

    set(rt "${RADAPTER_RUNTIME_DIR}")
    file(MAKE_DIRECTORY "${rt}")
    add_custom_target(radapter_runtime_build)

    set(musl_sysroot "")
    set(musl_source "")
    set(musl_obj "")
    set(RADAPTER_LLVM_SOURCE_DIR "" CACHE PATH
        "Pre-extracted LLVM source tree (skips the CPM fetch of ${RADAPTER_LLVM_VERSION})")
    if (RADAPTER_LLVM_SOURCE_DIR)
        set(llvm_source "${RADAPTER_LLVM_SOURCE_DIR}")
    else()
        CPMAddPackage(NAME llvm_project
            URL "https://github.com/llvm/llvm-project/releases/download/llvmorg-${RADAPTER_LLVM_VERSION}/llvm-project-${RADAPTER_LLVM_VERSION}.src.tar.xz"
            URL_HASH SHA256=${RADAPTER_LLVM_SHA256}
            DOWNLOAD_ONLY YES)
        set(llvm_source "${llvm_project_SOURCE_DIR}")
    endif()

    set(musl_triple "")
    set(musl_arch "")
    set(target_flags "")
    set(link_flags "")
    radapter_musl_triple(musl_triple musl_arch)
    radapter_build_musl(musl_sysroot musl_source musl_obj
        "${musl_triple}" "${musl_arch}" "${radapter_cross}")
    if (radapter_cross)
        string(JOIN " " target_flags
            "--target=${musl_triple}" "--sysroot=${musl_sysroot}")
        radapter_build_builtins("${llvm_source}" "${rt}"
            "${musl_triple}" "${musl_arch}" "${musl_sysroot}" clang_resource_dir)
        string(APPEND target_flags " -resource-dir=${clang_resource_dir}")
        set(link_flags "${target_flags} -fuse-ld=lld -rtlib=compiler-rt -unwindlib=none -static")
    else()
        string(JOIN " " target_flags
            "--target=${musl_triple}" "--sysroot=${musl_sysroot}" "--gcc-toolchain=/usr")
        # libunwind comes from RADAPTER_LIBCXX_LIBRARIES; the implicit
        # libgcc_eh would duplicate its _Unwind_* symbols
        set(link_flags "${target_flags} -unwindlib=none -static")
    endif()
    message(STATUS "radapter: musl ${RADAPTER_MUSL_VERSION} (${musl_triple}) -> ${musl_sysroot}")

    radapter_libcxx_commands("${llvm_source}" "${rt}/libcxx" "${target_flags}" "${link_flags}"
        ON "${radapter_cross}" "${musl_arch}"
        libcxx_includes libcxx_libraries)
    add_dependencies(radapter_runtime_build radapter_runtime_libcxx)
    message(STATUS "radapter: libc++ ${RADAPTER_LLVM_VERSION} (${rt}/libcxx)")

    # Apply the flags cache-wide: subprojects and try_compile checks must see
    # the same target libc and standard library as radapter itself. The base
    # values are kept so a reconfigure replaces the appended part instead of
    # growing it.
    set(libcxx_include_flags "")
    foreach (dir IN LISTS libcxx_includes)
        string(APPEND libcxx_include_flags " -I${dir}")
    endforeach()
    set(c_flags_extra "${target_flags}")
    set(cxx_flags_extra "${target_flags} -nostdinc++${libcxx_include_flags}")
    set(asm_flags_extra "${target_flags}")
    set(exe_link_extra "${link_flags} -nostdlib++")
    # shared objects are plugins: the SDK/libc++ symbols they import resolve
    # from the executable through solo, so they link no C++ runtime of their own
    set(shared_link_extra "${target_flags} -nostdlib++ -fuse-ld=lld")
    set(module_link_extra "${target_flags} -nostdlib++ -fuse-ld=lld")

    macro(_radapter_apply_rt_flags var extra)
        if (NOT DEFINED RADAPTER_RT_BASE_${var})
            set(RADAPTER_RT_BASE_${var} "${${var}}" CACHE INTERNAL "")
        endif()
        string(STRIP "${RADAPTER_RT_BASE_${var}} ${extra}" _rt_value)
        set(${var} "${_rt_value}" CACHE STRING "" FORCE)
    endmacro()
    _radapter_apply_rt_flags(CMAKE_C_FLAGS "${c_flags_extra}")
    _radapter_apply_rt_flags(CMAKE_CXX_FLAGS "${cxx_flags_extra}")
    _radapter_apply_rt_flags(CMAKE_ASM_FLAGS "${asm_flags_extra}")
    _radapter_apply_rt_flags(CMAKE_EXE_LINKER_FLAGS "${exe_link_extra}")
    _radapter_apply_rt_flags(CMAKE_SHARED_LINKER_FLAGS "${shared_link_extra}")
    _radapter_apply_rt_flags(CMAKE_MODULE_LINKER_FLAGS "${module_link_extra}")

    set(RADAPTER_MUSL_SYSROOT "${musl_sysroot}" PARENT_SCOPE)
    set(RADAPTER_MUSL_SOURCE_DIR "${musl_source}" PARENT_SCOPE)
    set(RADAPTER_MUSL_OBJ_DIR "${musl_obj}" PARENT_SCOPE)
    set(RADAPTER_MUSL_TRIPLE "${musl_triple}" PARENT_SCOPE)
    set(RADAPTER_MUSL_ARCH "${musl_arch}" PARENT_SCOPE)
    set(RADAPTER_MUSL_FLAGS "${target_flags}" PARENT_SCOPE)
    set(RADAPTER_MUSL_CROSS "${radapter_cross}" PARENT_SCOPE)
    set(RADAPTER_LLVM_SOURCE_DIR "${llvm_source}" PARENT_SCOPE)
    set(RADAPTER_LIBCXX_INCLUDE_DIRS "${libcxx_includes}" PARENT_SCOPE)
    set(RADAPTER_LIBCXX_LIBRARIES "${libcxx_libraries}" PARENT_SCOPE)
    if (radapter_cross)
        set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE PARENT_SCOPE)
    endif()
endfunction()

# solo's dlfcn.h maps dlopen/dlsym/dlclose/dlerror onto the in-process ELF
# loader. Its static library is compiled against the musl source headers and
# libc++, with generated libc symbol tables.
function(radapter_setup_solo out_include_dir out_target out_extra_target)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    CPMAddPackage(NAME solo
        URL "https://github.com/pg83/solo/archive/${RADAPTER_SOLO_COMMIT}.tar.gz"
        URL_HASH SHA256=${RADAPTER_SOLO_SHA256}
        PATCHES
            "${RADAPTER_DEPS_DIR}/solo-deadline-null.patch"
        DOWNLOAD_ONLY YES)
    set(solo_src "${solo_SOURCE_DIR}")
    set(solo_build "${RADAPTER_RUNTIME_DIR}/solo")
    file(MAKE_DIRECTORY "${solo_build}/lib" "${solo_build}/ext" "${solo_build}/include")
    # Source files are staged (not compiled) here: musl_tls.c reaches musl's
    # private headers by the relative path ../ext/musl
    file(COPY "${solo_src}/lib/" DESTINATION "${solo_build}/lib")
    configure_file("${solo_src}/lib/dlfcn.h" "${solo_build}/include/dlfcn.h" COPYONLY)
    if (NOT EXISTS "${solo_build}/ext/musl")
        file(CREATE_LINK "${RADAPTER_MUSL_SOURCE_DIR}" "${solo_build}/ext/musl" SYMBOLIC)
    endif()

    set(solo_stamp "${solo_build}/solo.stamp")
    add_custom_command(OUTPUT "${solo_stamp}"
        COMMAND ${Python3_EXECUTABLE} "${solo_src}/dev/generate_symbol_headers.py"
            musl "${solo_src}/lib/musl_symbols_${RADAPTER_MUSL_ARCH}.json"
            "${solo_build}/lib/musl_symbols.json.h"
        COMMAND ${Python3_EXECUTABLE} "${solo_src}/dev/generate_symbol_headers.py"
            glibc "${solo_src}/lib/glibc_symbols_${RADAPTER_MUSL_ARCH}.json"
            "${solo_build}/lib/glibc_symbols.json.h"
        COMMAND ${CMAKE_COMMAND} -E touch "${solo_stamp}"
        DEPENDS "${solo_src}/dev/generate_symbol_headers.py"
            "${solo_src}/lib/musl_symbols_${RADAPTER_MUSL_ARCH}.json"
            "${solo_src}/lib/glibc_symbols_${RADAPTER_MUSL_ARCH}.json"
        COMMENT "Generating solo libc symbol tables"
        VERBATIM)
    add_custom_target(radapter_runtime_solo DEPENDS "${solo_stamp}")

    set(solo_sources
        bionic_shim.cpp bundle.cpp dlfcn.cpp enter.cpp elf_loader.cpp elf_loader.S
        fts.cpp glibc_shim.cpp glibc_shim.S glibc_stubs.cpp hash.cpp iface_handle.cpp
        musl_provider.cpp musl_symbols.cpp musl_tls.c thread_tls.cpp)
    list(TRANSFORM solo_sources PREPEND "${solo_build}/lib/")
    add_library(radapter_solo STATIC ${solo_sources})
    add_dependencies(radapter_solo radapter_runtime_solo)
    set_target_properties(radapter_solo PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    # SYSTEM keeps the musl headers (and every other solo include dir) after
    # libc++'s `-I`, which libc++ requires so its C header wrappers win
    target_include_directories(radapter_solo SYSTEM PRIVATE
        "${solo_build}/lib"
        "${RADAPTER_MUSL_SOURCE_DIR}/arch/${RADAPTER_MUSL_ARCH}"
        "${RADAPTER_MUSL_SOURCE_DIR}/arch/generic"
        "${RADAPTER_MUSL_OBJ_DIR}/include"
        "${RADAPTER_MUSL_SOURCE_DIR}/include"
        "${RADAPTER_MUSL_SOURCE_DIR}/src/internal"
        "${RADAPTER_MUSL_SOURCE_DIR}/src/include"
        "${RADAPTER_LLVM_SOURCE_DIR}/libcxx/src"
        "${RADAPTER_LLVM_SOURCE_DIR}/libcxx/src/include"
        "${RADAPTER_LLVM_SOURCE_DIR}/libcxxabi/src"
        "${RADAPTER_LLVM_SOURCE_DIR}/libunwind/include"
        "${RADAPTER_LLVM_SOURCE_DIR}/libunwind/src")
    target_compile_definitions(radapter_solo PRIVATE COMPILE_DLOPEN _GNU_SOURCE)
    target_compile_options(radapter_solo PRIVATE
        -ffunction-sections -fdata-sections -fno-stack-protector
        -fno-omit-frame-pointer -fcf-protection=none
        -Wno-bitwise-op-parentheses -Wno-shift-op-parentheses)

    set(${out_include_dir} "${solo_build}/include" PARENT_SCOPE)
    set(${out_target} radapter_solo PARENT_SCOPE)
    set(${out_extra_target} radapter_runtime_solo PARENT_SCOPE)
endfunction()

# Collects the transitive include directories of a target without linking any
# of its libraries (a musl plugin gets the SDK headers only, its symbols come
# from the executable through solo).
function(radapter_usage_include_dirs target out_var)
    set(result)
    set(seen)
    set(queue "${target}")
    while (queue)
        list(POP_FRONT queue t)
        if (t IN_LIST seen)
            continue()
        endif()
        list(APPEND seen "${t}")
        if (NOT TARGET "${t}")
            continue()
        endif()
        get_target_property(dirs "${t}" INTERFACE_INCLUDE_DIRECTORIES)
        if (dirs)
            list(APPEND result ${dirs})
        endif()
        get_target_property(libs "${t}" INTERFACE_LINK_LIBRARIES)
        if (libs)
            foreach (l IN LISTS libs)
                if (l MATCHES "^\\$<LINK_ONLY:(.*)>$")
                    set(l "${CMAKE_MATCH_1}")
                endif()
                if (TARGET "${l}")
                    list(APPEND queue "${l}")
                endif()
            endforeach()
        endif()
    endwhile()
    list(REMOVE_DUPLICATES result)
    set(${out_var} "${result}" PARENT_SCOPE)
endfunction()

# Order-only dependency from every target to the runtime build, so nothing is
# compiled before the musl sysroot, libc++ and LuaJIT exist.
function(radapter_add_runtime_dependencies dir)
    get_directory_property(targets DIRECTORY "${dir}" BUILDSYSTEM_TARGETS)
    get_directory_property(subdirs DIRECTORY "${dir}" SUBDIRECTORIES)
    foreach (t IN LISTS targets)
        if (t MATCHES "^radapter_runtime_")
            continue()
        endif()
        get_target_property(imported "${t}" IMPORTED)
        get_target_property(type "${t}" TYPE)
        if (imported OR type STREQUAL "INTERFACE_LIBRARY")
            continue()
        endif()
        # shared libraries pulled in by dependencies are unused by a static
        # binary (and cannot link against musl's static archive)
        if (RADAPTER_MUSL AND type STREQUAL "SHARED_LIBRARY" AND NOT t MATCHES "^radapter")
            set_target_properties("${t}" PROPERTIES EXCLUDE_FROM_ALL TRUE)
            continue()
        endif()
        add_dependencies("${t}" radapter_runtime_build)
    endforeach()
    foreach (s IN LISTS subdirs)
        radapter_add_runtime_dependencies("${s}")
    endforeach()
endfunction()
