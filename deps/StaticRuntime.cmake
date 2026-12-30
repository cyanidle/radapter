# Fully static runtime for RADAPTER_MUSL:
#
#   RADAPTER_MUSL   target musl libc (built from musl sources into a sysroot)
#                   and link a fully static executable. C++ is linked
#                   statically against the Alpine Linux libstdc++ and libgcc
#                   (musl build); no libc++ is used anywhere.
#                   Alpine ships musl + libstdc++ static archives for both
#                   x86_64 and aarch64; RADAPTER_ALPINE_SYSROOT points at an
#                   Alpine rootfs with musl-dev, libstdc++-dev and gcc
#                   (scripts/alpine-sysroot.sh creates one).
#                   Runtime plugins always go through the solo ELF loader
#                   (https://github.com/pg83/solo): Qt is a glibc library and
#                   is loaded at runtime through solo.
#
# The system Qt is linked against libstdc++/glibc and cannot be linked into a
# static binary; a GUI musl build loads it through solo as a runtime plugin.
#
# musl is built from source at configure time (CPM), LuaJIT compiles in the
# build graph. Every other target gets an order-only dependency on
# `radapter_runtime_build` (see radapter_add_runtime_dependencies, called at
# the end of the top-level CMakeLists.txt), so a parallel build cannot compile
# anything before its libc headers exist.

set(RADAPTER_DEPS_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(RADAPTER_MUSL_VERSION "1.2.6")
set(RADAPTER_MUSL_SHA256 "d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a")
set(RADAPTER_LUAJIT_COMMIT "b82d612fe6d4d9901e63cb9fb9d7ddd201b03180")
set(RADAPTER_LUAJIT_SHA256 "f3d3ac2702e8fac5e7db30d8ac8092e5180113f769d6f5ae0ac88d1f79c2ae9e")
# cyanidle/solo's main carries the NULL-deadline fix for the pthread
# clockwait/join shims that Qt triggers (upstream pg83/solo is the base) and
# two load-path optimizations: the generated glibc symbol tables are sorted
# with compile-time lengths (the shim's adapter no longer builds its lookup
# maps per load), and searchScope reuses its queue and stamps the visited
# images with an epoch instead of allocating on every lookup.
set(RADAPTER_SOLO_COMMIT "c76bc1e7aca911db4b617c8de25d99c3c0f00043")
set(RADAPTER_SOLO_SHA256 "8b0fc3e15e64fe6ab35e7cddb925ec8d1f2b51fd367382e6011a8b8e81936121")

set(RADAPTER_ALPINE_SYSROOT "" CACHE PATH
    "Alpine rootfs with musl-dev, libstdc++-dev and gcc (scripts/alpine-sysroot.sh)")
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

# Builds musl into a sysroot. This happens at configure time: dependency
# feature probes (check_type_size, symbol checks, try_run) link real target
# executables, so a linkable musl libc has to exist before the dependency
# subprojects are configured. musl itself is small and builds in seconds;
# LuaJIT compiles in the build graph.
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

    set(musl_rebuild FALSE)
    if (NOT EXISTS "${sysroot}/usr/lib/libc.a" OR NOT EXISTS "${sysroot}/usr/include/linux/futex.h")
        set(musl_rebuild TRUE)
    endif()
    # glibc-compiled objects (loaded through solo) read tcb/pthread_self/the
    # stack canary from the glibc TCB offsets, and aarch64 glibc's
    # pthread_mutex_t is 48 bytes where musl's is 40 (x86_64: 40 on both);
    # lay musl's TCB and aarch64 mutex out to match.
    # The tree is always re-extracted for the patch: a build dir from an older
    # layout must not keep its half-patched sources.
    set(musl_patches
        "${RADAPTER_DEPS_DIR}/musl-glibc-tcb.patch"
        "${RADAPTER_DEPS_DIR}/musl-aarch64-mutex.patch")
    set(musl_patch_sha "")
    foreach (p IN LISTS musl_patches)
        file(SHA256 "${p}" p_sha)
        string(APPEND musl_patch_sha "${p_sha}\n")
    endforeach()
    string(STRIP "${musl_patch_sha}" musl_patch_sha)
    set(patch_stamp_text "")
    if (EXISTS "${source}/.radapter-patches")
        file(READ "${source}/.radapter-patches" patch_stamp_text)
        string(STRIP "${patch_stamp_text}" patch_stamp_text)
    endif()
    if (NOT patch_stamp_text STREQUAL musl_patch_sha)
        file(REMOVE_RECURSE "${source}")
        file(MAKE_DIRECTORY "${extract}")
        radapter_exec("${extract}" ${CMAKE_COMMAND} -E tar xzf "${tarball}")
        foreach (p IN LISTS musl_patches)
            radapter_exec("${source}" patch -p1 -s -i "${p}")
        endforeach()
        file(WRITE "${source}/.radapter-patches" "${musl_patch_sha}\n")
        set(musl_rebuild TRUE)
    endif()
    if (NOT EXISTS "${source}/config.mak")
        set(musl_rebuild TRUE)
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
    if (musl_rebuild)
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

# Copies the Alpine libstdc++/libgcc development bits (static archives and
# headers) into the musl sysroot, laid out for clang: the gcc install dir and
# the C++ config headers are named after the target triple clang expects, not
# Alpine's <arch>-alpine-linux-musl.
function(radapter_import_libstdcxx alpine sysroot triple arch)
    if (NOT EXISTS "${alpine}/usr/include/c++" OR NOT EXISTS "${alpine}/usr/lib/gcc"
            OR NOT EXISTS "${alpine}/usr/lib/libstdc++.a")
        message(FATAL_ERROR "RADAPTER_ALPINE_SYSROOT=${alpine} is not an Alpine rootfs with "
            "musl-dev, libstdc++-dev and gcc installed (scripts/alpine-sysroot.sh)")
    endif()
    set(alpine_triple "${arch}-alpine-linux-musl")
    file(GLOB _gcc_dirs LIST_DIRECTORIES true "${alpine}/usr/lib/gcc/${alpine_triple}/*")
    list(SORT _gcc_dirs)
    list(GET _gcc_dirs -1 _gcc_dir)
    get_filename_component(gcc_version "${_gcc_dir}" NAME)
    set(gcc_install "${sysroot}/usr/lib/gcc/${triple}/${gcc_version}")
    set(cxx_include "${sysroot}/usr/include/c++/${gcc_version}")
    set(release "unknown")
    if (EXISTS "${alpine}/etc/alpine-release")
        file(READ "${alpine}/etc/alpine-release" release)
        string(STRIP "${release}" release)
    endif()
    set(stamp "${sysroot}/.radapter-alpine")
    set(stamp_text "")
    if (EXISTS "${stamp}")
        file(READ "${stamp}" stamp_text)
    endif()
    if (NOT stamp_text STREQUAL "${alpine}|${release}"
            OR NOT EXISTS "${gcc_install}/libgcc_eh.a"
            OR NOT EXISTS "${cxx_include}"
            OR NOT EXISTS "${sysroot}/usr/lib/libstdc++.a")
        file(MAKE_DIRECTORY "${sysroot}/usr/lib/gcc/${triple}" "${sysroot}/usr/include/c++")
        file(COPY "${_gcc_dir}/" DESTINATION "${gcc_install}")
        file(COPY "${alpine}/usr/include/c++/${gcc_version}" DESTINATION "${sysroot}/usr/include/c++")
        set(config_link "${cxx_include}/${triple}")
        if (NOT EXISTS "${config_link}")
            file(CREATE_LINK "${alpine_triple}" "${config_link}" SYMBOLIC)
        endif()
        foreach (lib libstdc++.a libatomic.a)
            if (EXISTS "${alpine}/usr/lib/${lib}")
                configure_file("${alpine}/usr/lib/${lib}" "${sysroot}/usr/lib/${lib}" COPYONLY)
            endif()
        endforeach()
        file(WRITE "${stamp}" "${alpine}|${release}\n")
    endif()
    message(STATUS "radapter: libstdc++ ${gcc_version} (Alpine ${alpine})")
endfunction()

function(radapter_setup_static_runtime)
    if (NOT RADAPTER_MUSL)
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
    if (NOT RADAPTER_ALPINE_SYSROOT)
        message(FATAL_ERROR "RADAPTER_MUSL needs an Alpine sysroot: pass "
            "-DRADAPTER_ALPINE_SYSROOT=<rootfs> (scripts/alpine-sysroot.sh creates one)")
    endif()

    set(musl_triple "")
    set(musl_arch "")
    set(target_flags "")
    set(link_flags "")
    radapter_musl_triple(musl_triple musl_arch)
    radapter_build_musl(musl_sysroot musl_source musl_obj
        "${musl_triple}" "${musl_arch}" "${radapter_cross}")
    radapter_import_libstdcxx("${RADAPTER_ALPINE_SYSROOT}" "${musl_sysroot}"
        "${musl_triple}" "${musl_arch}")
    string(JOIN " " target_flags
        "--target=${musl_triple}" "--sysroot=${musl_sysroot}")
    # lld for every link: cmake/musl_sdk_sections.ld (the executable's SDK
    # sections) relies on lld's archive-member matching in file patterns.
    # static-pie, not -static: only a position-independent executable carries
    # a dynamic section, and its .dynsym (restricted to the SDK API by the
    # generated version script) is what survives strip for the plugin
    # provider. No interpreter is involved: the executable stays fully static.
    set(link_flags "${target_flags} -fuse-ld=lld -static-pie")
    message(STATUS "radapter: musl ${RADAPTER_MUSL_VERSION} (${musl_triple}) -> ${musl_sysroot}")

    # Apply the flags cache-wide: subprojects and try_compile checks must see
    # the same target libc and standard library as radapter itself. The base
    # values are kept so a reconfigure replaces the appended part instead of
    # growing it.
    #
    # Function sections + gc-sections/ICF drop the unreachable libc/boost/lua
    # code the static link would otherwise keep (~1.5 MB of text); the exported
    # SDK API is rooted by the links' --export-dynamic. RELR packs the
    # static-pie relative relocations (musl >= 1.2.4 reads DT_RELR): .rela.dyn
    # 860 KB -> 8 KB.
    set(c_flags_extra "${target_flags} -ffunction-sections -fdata-sections")
    set(cxx_flags_extra "${target_flags} -stdlib=libstdc++ -ffunction-sections -fdata-sections")
    set(asm_flags_extra "${target_flags}")
    set(exe_link_extra "${link_flags} -stdlib=libstdc++ -Wl,--gc-sections -Wl,--icf=all -Wl,--pack-dyn-relocs=relr")
    set(shared_link_extra "${target_flags} -stdlib=libstdc++ -fuse-ld=lld")
    set(module_link_extra "${target_flags} -stdlib=libstdc++ -fuse-ld=lld")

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
    if (radapter_cross)
        set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE PARENT_SCOPE)
    endif()
endfunction()

# solo's dlfcn.h maps dlopen/dlsym/dlclose/dlerror onto the in-process ELF
# loader. Its static library is compiled against the musl source headers and
# libstdc++, with generated libc symbol tables.
function(radapter_setup_solo out_include_dir out_target out_extra_target)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    CPMAddPackage(NAME solo
        URL "https://github.com/cyanidle/solo/archive/${RADAPTER_SOLO_COMMIT}.tar.gz"
        URL_HASH SHA256=${RADAPTER_SOLO_SHA256}
        DOWNLOAD_ONLY YES)
    set(solo_src "${solo_SOURCE_DIR}")
    set(solo_build "${RADAPTER_RUNTIME_DIR}/solo")
    file(MAKE_DIRECTORY "${solo_build}/lib" "${solo_build}/ext" "${solo_build}/include")
    # Source files are staged (not compiled) here: musl_tls.c reaches musl's
    # private headers by the relative path ../ext/musl
    file(COPY "${solo_src}/lib/" DESTINATION "${solo_build}/lib")
    # aarch64: musl's pthread_mutex_t is padded to glibc's 48 bytes (see
    # musl-aarch64-mutex.patch), so the shim's size assertion must allow it.
    set(solo_shim "${solo_build}/lib/glibc_shim.cpp")
    file(READ "${solo_shim}" solo_shim_text)
    string(FIND "${solo_shim_text}" "static_assert(sizeof(pthread_mutex_t) == 48" solo_shim_padded)
    if (solo_shim_padded EQUAL -1)
        radapter_exec("${solo_build}" patch -p1 -s -i
            "${RADAPTER_DEPS_DIR}/solo-aarch64-mutex-size.patch")
    endif()
    # a failed load rolls back the images it mapped: no stale entries, no
    # mappings left behind, and another plugin needing those shared libraries
    # still loads afterwards (first-fitting the Qt plugins through solo). The
    # fork carries the same fix on top of RADAPTER_SOLO_COMMIT; once that commit
    # is pushed, bump the pin and drop this patch.
    set(solo_loader "${solo_build}/lib/elf_loader.cpp")
    file(READ "${solo_loader}" solo_loader_text)
    string(FIND "${solo_loader_text}" "discardFailedClosure" solo_loader_rollback)
    if (solo_loader_rollback EQUAL -1)
        radapter_exec("${solo_build}" patch -p1 -s -i
            "${RADAPTER_DEPS_DIR}/solo-failed-load-cleanup.patch")
    endif()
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
    # SYSTEM keeps the musl headers after the compiler's own C++ headers
    target_include_directories(radapter_solo SYSTEM PRIVATE
        "${solo_build}/lib"
        "${RADAPTER_MUSL_SOURCE_DIR}/arch/${RADAPTER_MUSL_ARCH}"
        "${RADAPTER_MUSL_SOURCE_DIR}/arch/generic"
        "${RADAPTER_MUSL_OBJ_DIR}/include"
        "${RADAPTER_MUSL_SOURCE_DIR}/include"
        "${RADAPTER_MUSL_SOURCE_DIR}/src/internal"
        "${RADAPTER_MUSL_SOURCE_DIR}/src/include")
    target_compile_definitions(radapter_solo PRIVATE COMPILE_DLOPEN _GNU_SOURCE)
    target_compile_options(radapter_solo PRIVATE
        -ffunction-sections -fdata-sections -fno-stack-protector
        -fno-omit-frame-pointer -fcf-protection=none
        -Wno-bitwise-op-parentheses -Wno-shift-op-parentheses)

    set(${out_include_dir} "${solo_build}/include" PARENT_SCOPE)
    set(${out_target} radapter_solo PARENT_SCOPE)
    set(${out_extra_target} radapter_runtime_solo PARENT_SCOPE)
endfunction()

# Order-only dependency from every target to the runtime build, so nothing is
# compiled before the musl sysroot and LuaJIT exist.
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
