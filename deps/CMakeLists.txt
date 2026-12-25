CPMAddPackage("gh:cyanidle/describe@3.1")
CPMAddPackage("gh:p-ranav/argparse@3.1")
CPMAddPackage("gh:cyanidle/glua@2.1.1")
CPMAddPackage("gh:fmtlib/fmt#11.0.2")
CPMAddPackage("gh:SpartanJ/efsw#0c70ed2")


set(BOOST_ENABLE_CMAKE ON)
set(BOOST_SKIP_INSTALL_RULES ON)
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
)

CPMAddPackage(NAME rpcxx
  GITHUB_REPOSITORY Neolant-Service/rpcxx
  GIT_SHALLOW YES
  VERSION 2.5
  EXCLUDE_FROM_ALL YES
)

CPMAddPackage(NAME hiredis
  GITHUB_REPOSITORY cyanidle/hiredis
  GIT_SHALLOW YES
  VERSION 1.2.5
  GIT_TAG 77bcc73
  OPTIONS
    "DISABLE_TESTS ON"
    "ENABLE_SSL ON"
    "BUILD_SHARED_LIBS OFF"
  PATCHES
    ./hiredis-min_cmake.patch
    ./hiredis-cert_null.patch
    ./hiredis-install.patch
)

set(CMAKE_THREAD_PREFER_PTHREAD TRUE)
set(THREADS_PREFER_PTHREAD_FLAG TRUE)
find_package(Threads REQUIRED)

target_link_libraries(efsw-static PUBLIC Threads::Threads)

include(../cmake/SystemLink.cmake)

if (RADAPTER_JIT OR RADAPTER_JIT_STATIC) #libluajit2-5.1-dev
  find_package(luajit)
  if (luajit_FOUND)
    add_library(radapter-lua INTERFACE)
    target_link_libraries(radapter-lua INTERFACE luajit::luajit)
  else()
    find_package(PkgConfig REQUIRED QUIET)
    pkg_check_modules(LJIT luajit REQUIRED)
    add_library(radapter-lua INTERFACE)
    target_include_system_directories(radapter-lua INTERFACE ${LJIT_INCLUDE_DIRS})
    target_link_directories(radapter-lua INTERFACE ${LJIT_LIBRARY_DIRS})
    if (RADAPTER_JIT_STATIC)
      target_link_libraries(radapter-lua INTERFACE ${LJIT_STATIC_LIBRARIES})
    else() #RADAPTER_JIT
      target_link_libraries(radapter-lua INTERFACE ${LJIT_LIBRARIES})
    endif()
  endif()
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