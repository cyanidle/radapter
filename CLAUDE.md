# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

radapter ("Redis Adapter") is **NodeJS-style plumbing software for industrial/embedded
integration**: it wires together a zoo of devices, protocols and databases and exposes them
to simple, usable **Lua** scripts. The C++/Qt6 engine provides *workers* (Modbus,
Websocket, Redis, SQL, Serial, CAN/Cyphal, GUI/QML); Lua scripts instantiate them, validate
their config, and connect them into message **pipelines**.

The architecture is deliberately **extensible two ways**:
1. **Direct linking** against `radapter-sdk` (the engine is a shared library with a public
   SDK in `include/radapter/`) — build your own executable or embed the `Instance`.
2. **Native plugins** — separate `.so`s that depend only on `radapter-sdk`, loaded at
   runtime from Lua via `load_plugin(...)`. See `plugins/test.cpp` for the reference.

## Build & run

```bash
# Configure + build (Ninja). Dependencies are fetched via CPM at configure time.
cmake -B build -G Ninja
cmake --build build -j $(nproc)

# Run a script
build/bin/radapter tests/basic.lua

# Print JSON schema of every registered worker/config, then exit
build/bin/radapter --schema

# Other useful flags
build/bin/radapter --watch-dir . examples/modbus/modbus.lua  # hot reload on file change
build/bin/radapter --gui examples/chat/client.lua  # quits when the last window closes
build/bin/radapter --gui-no-auto-quit examples/chat/client.lua  # keep running after the window closes
build/bin/radapter --gui --gui-record /tmp/out.json script.lua  # record all GUI interactions
build/bin/radapter --debug tests/basic.lua          # Mobdebug remote debugger :8172
build/bin/radapter --debug-vscode tests/basic.lua   # VSCode Mobdebug variant
build/bin/radapter --definitions                      # print the Lua API stub (definitions.lua), exit
build/bin/radapter -e 'log.info("hi")'              # eval inline; --gui enables QML
# trailing args after the script file land in the Lua global `args`:
# a bare token stays positional (args[1], args[2]...), `key=value` becomes args.key
build/bin/radapter examples/serial/serial.lua /dev/ttyUSB0 baud=115200
```

Windows (MSVC + conan + Ninja): Qt 6 and LuaJIT come from conan, built from source when
the cache lacks them; the script deploys the conan runtime DLLs next to
`build/Release/bin/radapter.exe` through the conan deployer `scripts/conan_deploy.py`
(`conanfile.py` writes that bin's `qt.conf`, so the build tree runs without env setup),
runs ctest and with `-Pack` builds the WiX MSI (`radapter-<version>-windows-x86_64.msi`:
the engine is the required feature, the Qt GUI plugin and its Qt runtime the optional
one):

```powershell
scripts/build-windows.ps1              # conan install + configure + build + ctest
scripts/build-windows.ps1 -Pack        # ... and the MSI
scripts/build-windows.ps1 -NoGui -NoTests
```

MSVC opens no include path longer than 259 characters and the Qt build's moc includes
reach 235 below the conan cache, so the script moves a too-long
`%USERPROFILE%\.conan2\p` cache to `%USERPROFILE%\cc` (`-ConanStorage <dir>` overrides).

`--debug` caveat: every Lua entry point runs on a pool fiber's own Lua thread under
`lua_pcall`, and Lua debug hooks are per-thread — mobdebug can set breakpoints and step
code, but yields from its debug hooks do not work across those C-call boundaries.
Known limitation; don't try to "fix" it inside hook callbacks.

Set `CPM_SOURCE_CACHE` (e.g. `export CPM_SOURCE_CACHE="$HOME/.cache/CPM"`) to cache fetched
packages across builds/clones. On Clang the build tree's static libraries are thin
archives (`ar qcT`: an index over the objects instead of copies); the static SDK of a
`RADAPTER_STATIC` build stays a regular archive because it is an installed product (the
musl build, whose static SDK only feeds its executable, is exempt).

All arm64 builds are true cross-compiles on the build host, never emulated; toolchains
live in `cmake/toolchain/`. Static releases link mimalloc (`RADAPTER_MIMALLOC=ON`,
`scripts/packages.sh static-native`).
Plugins are ordinary libstdc++ C++ (no libc++ anywhere).

System deps (Ubuntu): `cmake ninja-build build-essential libpq-dev` plus, for the GUI
build, the Qt6 dev packages (`qt6-base-dev qt6-declarative-dev qt6-charts-dev
qml6-module-qtquick-controls`). TLS is fetched and built in-tree as small-aws-lc
(`deps/Ssl.cmake`, exposed as `OpenSSL::SSL`/`OpenSSL::Crypto` and `radapter::ssl`);
`RADAPTER_PREFER_SYSTEM_LIBS` (default `ON`) prefers the system OpenSSL (then `libssl-dev`)
and the system copies of the CPM deps when installed, falling back to the fetch. Full list
in README.md.

`scripts/packages.sh static-native [linux-x86_64] [linux-aarch64]` builds the fully
static executables into `out/<arch>/radapter` (`amd64`, `aarch64`): musl + Alpine static
libstdc++ for both Linux targets (aarch64 cross-compiled with
`cmake/toolchain/musl_aarch64.cmake`). The core builds no
plugins. Cross builds reuse the host-built tools (`radapter-embed`) from a separate host
build dir (`$HOST_BUILD`, default `out/static-build/host`); `scripts/host-embed-tool.sh`
builds that tool (the arm64 plugin images call it too and pass `-DRADAPTER_EMBED_TOOL`).

### Distributions

The distribution binaries (no packages) are built in Docker by `scripts/packages.sh`
(`PLATFORMS="amd64 arm64"`, `TARGETS="static gui libpq"`) and published by
`.github/workflows/distributions.yml` — every run has the `test` job (a glibc build on the
runner plus `ctest`) and the `dist` matrix (one docker build per target and architecture);
on a push to `main` `dist` is a test build with no artifacts, on a `v*` tag it uploads
its artifacts and the `publish` job (needs `test` and `dist`) collects them into a
`radapter-distributions` workflow artifact and a GitHub release with the binaries (the
release body lists the non-merge commit subjects since the previous `v*` tag, excluding
the version-bump commit; the
tag must match
`project(radapter VERSION ...)` in CMakeLists.txt — `scripts/version.sh` prints it, the
CI tag job compares them). `scripts/release.sh [X.Y.Z]` cuts a release: bumps the version
in CMakeLists.txt (default: current patch + 1), commits on `main`, tags `v<version>` and
pushes both. Because both refs are pushed back to back, the `guard` job debounces a
branch push: it waits a minute and skips the run when a tag points at its commit, so a
release builds once — in the tag run (`guard` gates `test`, `dist`, `windows-deps` and
`windows`; a workflow dispatch and a tag push run unconditionally). `DOCKER_CACHE=gha` makes the script pass `--cache-from/--cache-to
type=gha` with a scope per target/arch, which keeps the image layers and the CPM source
cache of the Dockerfiles (`--mount=type=cache,target=/cpm`) between workflow runs. The
files land in `out/` under their release names, unstripped:
`radapter-linux-{x86_64,aarch64}` (static musl, mimalloc),
`libradapter_qt{6,5}-linux-{x86_64,aarch64}.so`, `libradapter_pq-linux-{x86_64,aarch64}.so`.
`windows-deps` (`scripts/build-windows.ps1 -DepsOnly`) installs the conan dependencies —
Qt 6 and LuaJIT are built from conan sources on the first run (~30 min), the conan cache
(`~/.conan2`, `~/cc`) keeps the later ones short — and `windows` builds beside `test` on
every build (`windows-2022`, conan + WiX 5, `scripts/build-windows.ps1 -Pack`, which runs
ctest on the MSVC build too). On a tag `windows` publishes
`radapter-<version>-windows-x86_64.msi` (the Qt GUI is an optional installer feature);
`publish` needs `test`, `dist` and `windows`. The ROS 2 plugin is a project of its own and not part of the
distributions.

- `scripts/Dockerfile.static` — fully static musl/Alpine libstdc++/solo executable,
  built on ubuntu:24.04 with clang-21; the Alpine sysroot comes from `alpine:3.22` apk
  (`scripts/alpine-sysroot.sh`); `scripts/packages.sh static-native` adds mimalloc.
- `scripts/Dockerfile.gui` — the Qt GUI plugins, each built on the oldest
  distribution packaging its Qt major version so the glibc/libstdc++ requirements
  stay low: `radapter_qt5` on ubuntu:20.04 (glibc 2.31, Qt 5.12, clang-21, SDK deps
  fetched like libpq) and `radapter_qt6` on ubuntu:22.04 (glibc 2.35, Qt 6.2). Both
  accept `APT_MIRROR`/`APT_PORTS_MIRROR` build args (packages.sh passes them from the
  same-named environment variables) for local builds behind a mirror.
- `scripts/Dockerfile.libpq` — `plugins/pq` built on ubuntu:20.04 (glibc 2.31); CMake from
  the Kitware binary (focal's 3.16 is too old for the pinned curl) and the SDK's dependencies
  fetched from source (focal's OpenSSL 1.1 is too old for it).
  Each plugin image builds the shared SDK (`-DRADAPTER_SDK_ONLY=ON` plus the plugin's
  own option) and links its plugin against it like any glibc DSO: libstdc++/libgcc/libc
  load from the host, SDK symbols resolve from the static exe through solo, and solo's
  glibc bridge serves libc (upstream solo, no fork). All arm64 builds are true
  cross-compiles on the build platform (no emulation); the plugin images carry the
  arm64 LuaJIT/OpenSSL dev packages in their sysroots because the shared SDK they build
  links them (the plugins themselves do not).

### Key CMake options

- `RADAPTER_JIT` / `RADAPTER_JIT_STATIC` — use LuaJit instead of PUC-Rio Lua 5.4. JIT mode
  is **Lua 5.1 only**; embedded scripts ship as source instead of precompiled bytecode.
- `RADAPTER_GUI` (default `AUTO`) — builds the Qt GUI plugin (Core/Gui/Qml/Quick/Widgets:
  the `QML` worker, `QML_Tester`, recording/replay) loaded by `--gui`; the core/exe links
  no Qt; the headless build links and includes no Qt at all. Qt itself is found only in
  `plugins/gui/CMakeLists.txt`, which takes the first complete Qt — Qt6 before Qt5 — and
  builds one plugin for it, `radapter_qt6` or `radapter_qt5`, from the same sources
  (`RADAPTER_GUI_PLUGIN_NAME` is the target name; pass `-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON`
  to force the Qt5 build on a machine with both). Both plugins have category `gui`;
  `--gui` loads the first candidate that works (`FindPlugins` returns later names first,
  so `radapter_qt6` before `radapter_qt5`) and `--gui-plugin <name>` implies `--gui` and
  restricts the choice to that plugin name. `AUTO` enables GUI when a complete Qt is
  found at configure time and builds headless otherwise; `ON` requires one (fails the
  configure naming the missing components) and `OFF` forces headless. Every configure
  prints the resolved build kind and per-Qt found/missing components. Distribution
  builds always pass `ON`/`OFF` explicitly — `AUTO` would let the build host's Qt decide
  the variant. The `RADAPTER_MUSL` build ignores it: that core links no Qt and the GUI
  plugin is built separately with `RADAPTER_SDK_ONLY=ON`. The plugin sources use
  `plugins/gui/qt_compat.hpp` for the Qt5/Qt6 differences (variant type ids, mouse
  position, UTF-8 decoding); QML files that run on both need versioned imports (Qt5
  rejects unversioned ones) — `import QtQuick 2.15` plus `import QtQuick.Window 2.15` for
  `Window`.
- `RADAPTER_EMBED_TOOL` — path to a host-built `radapter-embed` (src/embed/embed_tool.cpp) for
  cross-compiles; the normal build builds and runs the tool itself. `scripts/host-embed-tool.sh`
  builds one for the build host.
- `RADAPTER_STATIC` — build the SDK static; **disables runtime plugins** (in the
  `RADAPTER_MUSL` build solo loads them anyway; other static builds can compile
  plugins in with `RADAPTER_STATIC_PLUGINS`, see below).
- `RADAPTER_STATIC_PLUGINS` (not `RADAPTER_MUSL`, not `RADAPTER_SDK_ONLY`) —
  semicolon list of plugins compiled into the executable: `pq`, `gui`, `ros`, `test`
  (the reference plugin, `plugins/test.cpp`). **Default `pq;test`** in a shared-SDK build
  and `pq;test;gui` in a static build (`RADAPTER_STATIC=ON`; `plugins/gui` appends `gui`
  to the default list; the Qt GUI plugin stays a
  runtime plugin in a shared-SDK build so the Qt6/Qt5 first-fitting choice happens at
  startup; `gui` when the GUI build is on, `pq` when `RADAPTER_PQ=ON`, `test`);
  it applies to normal shared-SDK builds (`RADAPTER_STATIC=OFF`) as well as static ones,
  so runtime plugins keep loading beside the compiled-in ones, the static registry
  consulted first. The plugin target becomes an OBJECT library built with
  `RADAPTER_STATIC_PLUGIN`; its `RADAPTER_PLUGIN` emits a `StaticPluginRegistration`
  instead of the exported `radapter_plugin_meta`/`radapter_plugin_entry` symbols
  (several plugins share one binary) and the objects are linked into `radapter`. The
  `gui` entry is resolved by `plugins/gui` into the one Qt plugin this build picked
  (`radapter_qt6` or `radapter_qt5`; `create_radapter_plugin(... STATIC)`).
  `RADAPTER_PLUGIN_SYMBOL(plugin, symbol)` registers a function as a named symbol of a
  compiled-in plugin (used for `radapter_gui_driver`; a no-op in a shared plugin).
  The
  SDK registry (`src/plugin/static_plugins.cpp`) then serves `load_plugin`/`find_plugin`/
  `plugin_meta` by metadata name and `OpenPluginLibrary`/`PluginLibrarySymbol`.
  The shared test
  plugin target stays (`radapter_test_plugin` for `plugin_search`/`examples`); the
  compiled-in copy is `radapter_test_plugin_static`. Unknown or duplicate names and
  incompatible options fail the configure; selecting `gui` needs the GUI build (missing
  Qt fails the configure; a static build with GUI on requires `gui` in the list),
  `ros` forces `RADAPTER_ROS2=ON`.
- `RADAPTER_MUSL` (Clang + lld, Linux, `RADAPTER_PREFER_SYSTEM_LIBS=OFF`, `RADAPTER_JIT`,
  no `pq`, no
  `RADAPTER_ROS2`, `RADAPTER_STATIC=ON`; every link uses lld — the SDK-sections linker
  script relies on its archive-member matching in file patterns) — target musl 1.2.6 built from source into a
  sysroot at configure time and link a fully static static-pie executable (see the
  `RADAPTER_PREFER_SYSTEM_LIBS` bullet for the plugin provider); C++ is the Alpine
  Linux musl libstdc++/libgcc imported from `RADAPTER_ALPINE_SYSROOT`
  (`scripts/alpine-sysroot.sh` creates one), no libc++. LuaJIT is built from source in
  the build graph. The CMake-built C/C++ objects compile with `-ffunction-sections
  -fdata-sections` (LuaJIT's own Makefile build does not) and every executable links with
  `--gc-sections --icf=all --pack-dyn-relocs=relr` (the exported SDK API is rooted by
  `--export-dynamic`; musl 1.2.6 reads DT_RELR; `--icf=all` folds identical functions, so
  code must not compare function addresses — `--icf=safe` costs ~75 KB if that ever
  matters). Runtime
  plugins always go through solo (see below). The musl tarball
  is fetched via CPM with a Debian-pool fallback; `RADAPTER_MUSL_TARBALL=<path>` uses a
  local copy. Two patches make its ABI match the glibc plugins it loads through solo:
  `deps/musl-glibc-tcb.patch` (x86_64 TCB at the glibc offsets) and
  `deps/musl-aarch64-mutex.patch` (aarch64 `pthread_mutex_t` padded to glibc's 48 bytes,
  so a `std::mutex`/`fut::Future` shared with a plugin keeps the same layout; x86_64 is
  40 on both). `deps/solo-aarch64-mutex-size.patch` lets the shim's size assertion
  accept that 48. The solo fork's commit pinned in `RADAPTER_SOLO_COMMIT` also rolls
  back a failed dlopen: images mapped for it that did not reach Ready are unmapped and
  forgotten, so a retry or another plugin needing the same shared libraries loads
  cleanly instead of hitting a stale "a previous load failed" entry (first-fitting the
  Qt plugins through solo). The toolchain keeps `CMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY` for
  the initial compiler check and `StaticRuntime` restores `EXECUTABLE` once the sysroot
  exists. Cross-compiling is supported: the target triple follows
  `CMAKE_SYSTEM_PROCESSOR` (see `cmake/toolchain/musl_aarch64.cmake`); a cross build
  needs the target kernel UAPI headers (`linux-libc-dev-arm64-cross` or
  `RADAPTER_MUSL_UAPI_DIR`) and an aarch64 Alpine sysroot; no gcc cross toolchain.
- `RADAPTER_PREFER_SYSTEM_LIBS` (default `ON`) — use installed system libraries found by
  pkg-config/find_package and fall back to the CPM fetch; must be `OFF` for `RADAPTER_MUSL`
  and for cross-compiles (`scripts/packages.sh` passes it explicitly).
  Runtime plugins in the `RADAPTER_MUSL` build go through the solo ELF loader
  (`dlopen`/`dlsym` on the static executable): the exe registers exactly its SDK API
  symbols as the provider behind `libradapter-sdk.so`. The executable is a
  **static-pie** — fully static, no interpreter; only a PIE carries a dynamic section,
  and `.dynsym` is what `strip` leaves in place. `cmake/musl_sdk_sections.ld` links the
  SDK API libraries (`radapter-sdk`, `fmt`, `rpcxx-future`, `rpcxx-json`; LuaJIT and libuv
  stay private — no plugin references them)
  into their own `.radapter_sdk.*` output sections; a first link of the exe keeps them
  next to a full symtab, `cmake/sdk_exports.py` writes the version script of exactly
  those symbols, and the final link exports them with `--export-dynamic` under it (the
  clang driver drops `-rdynamic` on a static-pie link, so the flag goes to the linker
  directly). `src/plugin/plugin_provider.cpp` registers every `.dynsym` entry — no
  symbol lists. libc, the C++ runtime and every other static library of the
  core (curl, websockets, hiredis, mosquitto, OpenSSL, sqlite, …) stay private to it: a glibc plugin
  binds libc through solo's glibc bridge and C++ through the host libstdc++ it was
  linked with. The musl
  build compiles no plugins: build them in a separate directory with
  `RADAPTER_SDK_ONLY=ON` against a glibc SDK.
- `RADAPTER_ROS2` — also build the out-of-tree ROS2 plugin under `plugins/ros/`.
- `RADAPTER_PQ` (default `ON`, `OFF` under `RADAPTER_SDK_ONLY` unless passed; forced
  `OFF` for `RADAPTER_MUSL`, and for `RADAPTER_STATIC` unless `pq` is in
  `RADAPTER_STATIC_PLUGINS`) — build the libpq SQL plugin (`plugins/pq/`), compiled
  into the executable by default, a runtime plugin otherwise.
- `RADAPTER_SDK_ONLY` — build only `radapter-sdk` plus the plugins selected by
  `RADAPTER_PQ`/`RADAPTER_ROS2`/`RADAPTER_GUI` (embedding / external plugin dev; also
  as a submodule — `create_radapter_plugin` links against the `radapter-sdk` target).
- `RADAPTER_TEST_PLUGIN` — a `libradapter_test_plugin.so` built against a glibc SDK;
  when set, the musl build's `plugin_solo` ctest loads it through solo.
- `RADAPTER_MIMALLOC` — use mimalloc as the allocator. Its object (`mimalloc-obj`) is
  linked into the executable (wrapped in an INTERFACE library it would silently not be);
  a static SDK never carries it, a shared SDK links it so embeddings get the allocator.
- `RADAPTER_DEPS_O1` (default `ON`) — compile fetched third-party dependencies at `-O1`
  in release builds (they are ~60% of the build's CPU time and sqlite3.c/aws-lc's bcm.c
  alone are ~25% of the wall; `-O1` cuts those ~25%). Lua's VM (`radapter-lua`), the
  allocator (`mimalloc-obj`) and the project's own targets keep the build's level; system
  libraries are untouched. LTO was measured and removed: under LuaJIT it bought ~4% of
  the benchmark suite (−1.5% with mimalloc) for +18–50% build time and a larger binary.
- `RADAPTER_COVERAGE` — instrument the SDK, the plugins, the executable and the tests
  for code coverage (Clang source-based `-fprofile-instr-generate -fcoverage-mapping`,
  GCC `--coverage`); the fetched deps stay uninstrumented. Rejected together with
  `RADAPTER_MUSL`. `scripts/coverage.sh [ctest args…]` configures
  and builds `build-coverage/` with Clang, runs ctest with a per-process profraw
  directory, merges and writes `out/coverage/{summary.txt,lcov.info,html/}`;
  `LLVM_PROFILE_FILE=<dir>/%p-%m.profraw` is required when running instrumented
  binaries by hand.
- `RADAPTER_SQL_PLUGINS` (default `sqlite`) / `RADAPTER_CAN_PLUGINS` (default
  `virtualcan;socketcan;slcan`) — semicolon lists of builtin backend plugins to compile into
  `radapter-sdk`. Excluded plugins are not built and their dependencies (sqlite3)
  are skipped; unknown or duplicate names fail the configure. Tests needing an excluded
  backend (`sql`, `smoke`, `can*`) are skipped.

### Adding CLI flags

`app/main.cpp` parses the CLI with `p-ranav/argparse` 3.2 (header-only, `deps/CMakeLists.txt`).
`ParseCli` builds the whole table and returns a `Cli` struct; argparse owns `--help`,
`--version` and the option syntax. Adding a flag means one `program.add_argument(...)`
entry there plus a read of the value afterwards (`program.present<T>(...)`,
`program.get<T>(...)`, `program.is_used(...)`; repeatable options use `append()` and
`get<std::vector<std::string>>`). `--schema` takes its worker names from the positional
`file` and `args` values.

Qt is created from the *parsed* flags (`cli.gui || cli.guiNoAutoQuit || record || replay`),
never from a raw-`argv` scan: a `--gui` that appears as an option value is data, not the
flag. `app/main.cpp` captures raw `argv` in `g_argv` at the very start of `main()` only so
`--reload-exec` can re-exec with exactly what the user passed. argparse has no `--`
terminator, so `ParseCli` splits the tokens at the first `--` itself: everything after it
stays positional (the script, then its arguments).

`get_arg(name_or_index, ...)` (in `src/scripts/builtins.lua`) is how scripts read the
CLI. The engine splits the raw tokens in C++ before any user code — `BuildCliArgs`
(`include/radapter/utils.hpp`) turns `key=value` (key of `[a-zA-Z0-9_-]+`) into
`args.key`, everything else stays positional in the array part — and registers the
resulting table as `args`, so scripts cannot re-run the reshape. `get_arg` fails on a missing argument unless an explicit fallback
is given (pass `nil` for an optional default); `check_args(spec)` rejects unknown named
keys.

The `--gui*` flags exist in every build (so scripts can pass them unconditionally); a
headless build rejects them right after parsing with an error instead of starting.

### Benchmarks

Performance benchmarks live under `bench/` (self-contained Lua scripts):

```bash
build/bin/radapter bench/run_all.lua          # PUC Lua build (reference numbers)
cmake --build build --target bench            # same, via the bench target
```

`bench/README.md` documents the methodology and the `Bench` plugin worker
(`bench/bench_plugin.cpp`, built next to the executable). Reference numbers and
derived per-node costs are in `bench/RESULTS.md`.

### Tests

There is no unit-test framework. Self-checking scripts live under `tests/`; runnable
demonstrations live under `examples/`.

**Tests (`tests/`)** are self-checking — the binary runs them and they exit 0 on success /
1 on failure. **ctest runs the whole suite** — the test registration lives in
`tests/CMakeLists.txt`; `tests/*.lua` are globbed (`CONFIGURE_DEPENDS`) and each
registered as its own ctest entry, so run `ctest` from the build directory; new
tests are auto-discovered. **The primary
smoke test is `tests/smoke.lua`** — run it after any engine change
(`build/bin/radapter tests/smoke.lua`); it constructs every worker that needs no external
hardware/services, verifies live roundtrips (websocket pairs, sqlite, a modbus slave/master
loopback, services, worker naming). `tests/modbus_loopback.lua` is a deeper ModbusSlave <->
ModbusMaster test; `tests/basic.lua` covers the Lua builtins (pipe/get/set);
`tests/local.lua` the local-IPC workers; `projects/scada/scada.lua test` runs the golden test suite;
`tests/tags.lua` the tag system (run with `--tags`); `tests/cli_args.lua` the CLI args
contract (`get_arg`, `check_args`); `tests/httpserver.lua` static files, Lua routes and raw
keep-alive/pipelining/POST-body framing;
`tests/qml_http.lua` a QML component served over HTTP (GUI builds only); the `qmlcore_test`
C++ target covers the QML-to-JS compiler.

After making some changes **ALWAYS** check result somehow

When the engine code (src/, include/) is touched, always run `ctest` from the build directory.
When the project (projects/) touches QML or Lua config files, always launch QML **headlessly**
to verify the visual components (write short test as inline -e "code" for example, dont forget to shutdown() at the end)

When writing a short test/`-e` snippet, always end it with `shutdown()` — otherwise the
event loop keeps running and the process hangs instead of exiting on success.

#### Offscreen visual verification with screenshots

For QML changes, prefer capturing a screenshot to verify rendering. Use `QT_QPA_PLATFORM=offscreen`
and the `QML_Tester` worker (available under `--gui`) to script interactions and capture
screenshots directly from Lua — no QML-side hooks needed:

```bash
QT_QPA_PLATFORM=offscreen build/bin/radapter --gui -e '
local qt = QML_Tester()
local view = QML { url = "projects/scada/configurator/Configurator.qml",
    properties = { pickable_types = {}, initial_schemas = {} } }
qt:wait(500)
qt:screenshot("/tmp/radapter_smoke.png")
shutdown()
'
```

After the test, inspect with `Read /tmp/radapter_smoke.png` — Claude Code can display PNGs
inline, making it easy to spot rendering regressions (blank areas, layout collapse, etc.).

##### Emulating UI input with `QML_Tester`

The `QML_Tester` worker can find QML items by `objectName`, read/write their properties,
inject mouse/keyboard events, and record/replay interaction sequences:

```lua
local qt = QML_Tester()
qt:wait(500)                            -- let the window render
qt:windows()                            -- list open QML windows
qt:find("submitBtn")                    -- locate an item by objectName
qt:prop("submitBtn", "text")            -- read a QML property
qt:set_prop("label", "text", "Done")    -- set a property
qt:click_item("submitBtn")              -- click center of an item
qt:click(200, 150)                     -- click at window coordinates
qt:key_click("Return")                 -- press a key
qt:type("hello")                       -- type text into focused control
qt:screenshot("/tmp/out.png")          -- capture window to PNG
qt:gc()                                 -- run the QML JS collector (drops unused JS objects)

-- Record a sequence of interactions, then replay it at 2x speed
qt:record_start()
qt:click(100, 200)
qt:key_click("Tab")
qt:replay_data(qt:record_stop("/tmp/rec.json"), 2.0)
```

Keys are named (`"Return"`, `"Tab"`, `"Escape"`, `"A"`, `"F1"`, …) or raw Qt key codes.
Key names are case-insensitive. Optional modifiers: `qt:key_click("A", "ctrl")` for Ctrl+A.
Mouse buttons: `qt:click(x, y, "right")` / `"middle"` (default `"left"`).

To make an item findable, set `objectName` on it in QML:
```qml
Button { objectName: "submitBtn"; text: "Submit" }
```

The tool records timestamps, coordinates, key codes, and button types. Replay injects the
same Qt events with the original delays (divided by the speed multiplier). Recording
captures real user input (mouse/key events via an event filter on the QQuickWindow);
replay feeds them back through `QCoreApplication::sendEvent()`.

##### Serious QML testing workflow

After making QML changes, verify them systematically — don't just eyeball the code:

1. **Screenshot the relevant state.** Use `QT_QPA_PLATFORM=offscreen` with `QML_Tester`:
   ```bash
   QT_QPA_PLATFORM=offscreen build/bin/radapter --gui -e '
   local qt = QML_Tester()
   QML { url = "projects/scada/configurator/Configurator.qml", properties = { ... } }
   qt:wait(500)
   qt:screenshot("/tmp/before.png")
   shutdown()
   '
   ```
   Inspect with `Read /tmp/before.png` — blank areas, layout collapse, clipped text are
   immediately visible.

2. **Emulate interactions and capture the result.** Script clicks, key presses, and text
   entry; screenshot after each step:
   ```lua
   qt:click_item("addWorkerBtn")
   qt:wait(300)
   qt:click_item("ModbusMaster")
   qt:wait(300)
   qt:screenshot("/tmp/after_add.png")
   ```

3. **Record/replay for rapid iteration.** Record a sequence once, replay it at speed:
   ```lua
   qt:record_start()
   -- … interact manually or via script …
   local json = qt:record_stop("/tmp/seq.json")
   -- Then replay at 2x speed:
   qt:replay("/tmp/seq.json", 2.0)
   ```
   Use `replay_data` to embed the JSON inline in a test snippet.

4. **Use `--gui-record` to capture full sessions.** Launch with `--gui-record <path>` to
   automatically record every GUI interaction from startup to shutdown (path is mandatory):
   ```bash
   build/bin/radapter --gui --gui-record /tmp/session.json script.lua
   ```
   The recording is saved on exit (normal shutdown, Ctrl+C, reload, or last-window-close).

   From QML, **`radapter.note("msg")`** interleaves a `{type:"note", t, msg}` marker into
   the active `--gui-record` stream (a noop when no recording is running — it does *not*
   log). Use it to annotate what the UI is doing at a given moment while diagnosing a
   timing bug: sprinkle `radapter.note(...)` in the suspect QML, record with `--gui-record`,
   then read the JSON to see the notes in event order. Replay ignores `note` entries.

5. **For difficult bugs, ask the user to record a reproduction.** If a QML bug resists
   scripting (complex drag-and-drop, timing-dependent behavior, a mystery interaction),
   ask: *"Could you record a JSON reproduction with `--gui-record /tmp/bug.json` and share
   it?"* The recording captures exact mouse/key/wheel events with timestamps — replay it
   verbatim, or inspect the JSON to understand the trigger sequence.

Always run tests with some timeout provided to avoid hanging

**Examples (`examples/`)** are documentation-grade demos; most need live hardware/services:
`modbus/modbus.lua` (a Modbus TCP device on :1502) and `modbus/modbus_table.lua` (a GUI
table, self-contained loopback), `redis.lua` (a Redis server), `serial/serial.lua` (a
serial port arg), `can.lua`/`cyphal.lua` (a CAN interface — see `examples/setup_vcan.sh`
for a virtual one), `plugin.lua` (pass the plugins build dir), `ros.lua` (ROS2 plugin).
`examples/demo/` is a small QML dashboard example and `examples/chat/` a headless server +
QML client. **Projects (`projects/`)** are full apps built on radapter: `projects/scada/`
is the schema-driven configurator (`--gui projects/scada/scada.lua config`).

### UI state persistence

`WindowSettings.qml` (in `projects/scada/configurator/`) persists an `ApplicationWindow`'s geometry,
maximized/fullscreen state, and screen assignment across sessions via `Qt.labs.settings`
(QSettings). `DetachableTabs.qml` persists its tab-group layout and detached-panel state.
Both are gated on the **global context property `persistUi`** — set from Lua in the `QML{}`
call's `properties` table:

- **Production** (`scada.lua config`): `persistUi = true` → saves to `~/.config/radapter/radapter.conf`
- **Production, no persistence** (pass `ui-no-persist` as trailing arg to `scada.lua config`): `persistUi = false`
- **Golden tests** (`scada.lua test`): `persistUi = false` → no QSettings I/O, so
  `QML_Tester` event recording/replay is not disrupted
- **Absent**: defaults to `true` (e.g. `scada.lua run` opening the HMI window)

When **recording a new golden**, pass `ui-no-persist` so the recorded events
don't include QSettings I/O side effects:
```bash
build/bin/radapter --gui --gui-record projects/scada/goldens/new.json \
    projects/scada/scada.lua config ui-no-persist
```

To disable persistence when writing ad-hoc QML test snippets, pass `persistUi = false`:
```lua
QML { url = "...", properties = { persistUi = false, ... } }
```

## Architecture

### Layers

- `app/main.cpp` → the `radapter` executable. Owns CLI parsing (`p-ranav/argparse`) and the
  `--watch-dir` hot-reload loop (which destroys the `Instance` and builds a fresh one on
  file change). The executable links no Qt in either build: without `--gui` it drives the
  instance's own libuv loop on the main thread (`Loop::Run()`, SIGINT/SIGTERM through
  `Loop::StartSignal`, efsw posting file events into that loop). `--gui` resolves the
  `gui` plugin candidates through `FindPlugins(log, "gui")` (first-fitting: later names
  first, so `radapter_qt6` before `radapter_qt5`; `--gui-plugin <name>` implies `--gui`
  and filters by name), opens candidates until one loads and exports
  `radapter_gui_driver`, and uses its `GuiDriver` (`include/radapter/gui_driver.hpp`):
  `initApplication` creates the `QApplication` on the **main thread** (Qt requires that on
  macOS; widget-capable, QtCharts renders through QtWidgets' `QGraphicsScene`) and
  `startLoop` runs `QCoreApplication::exec()` there, while the whole engine — the same
  reload loop, its `Instance`, Lua, fibers — runs on its own `std::thread` and asks the Qt
  loop to quit through `exit(code)` once it is done. `initInstance` binds a fresh instance
  to the Qt side. The driver also carries `hasApplication`, `onLastWindowClosed`/
  `onAboutToQuit`, `startRecording` and `replayFile`; the Qt application is torn down by
  `destroyApplication` (also registered with `atexit`, so an `exit()` from anywhere still
  destroys it before static destruction).
  `--pre-reload "<cmd>"` runs a shell command (e.g. `cmake --build build`) before each
  reload and skips the reload — keeping the current instance live — if the command fails.
  `--reload-exec` makes reload `execv` the (rebuilt) binary instead of rebuilding the
  `Instance` in-process, so changes baked into the executable (embedded QML/scripts) take
  effect; POSIX only, falls back to in-process reload elsewhere. A reload-in-flight guard
  ignores file events caused by the pre-reload command's own side effects (e.g. build
  output landing in a watched dir).
- `src/` → builds **`radapter-sdk`** (shared by default; `RADAPTER_API` = export/import).
  This is the engine: Lua VM wrapper, config/schema system, and all built-in workers.
- `include/radapter/` → the public SDK headers installed for SDK consumers and plugin
  authors (`radapter.hpp`, `worker.hpp`, `config.hpp`, `function.hpp`, `value.hpp`,
  `async_helpers.hpp`, `backoff.hpp`, `utils.hpp`, `sql.hpp`, `can.hpp`, `serial_port.hpp`,
  `logs.hpp`). They never include
  `lua.h` or `uv.h`: `lua_State` is an opaque pointer (the stack primitives `PushValue`
  needs are exported `detail::` functions) and `Loop` hides its uv loop behind the pimpl —
  so a plugin links neither LuaJIT nor libuv. Engine code reaches them through
  `src/lua.hpp` (the C API plus the `compat` shims) and `src/uv.hpp` (`UvLoop`).
- `plugins/` → independently-linked `.so`s depending only on `radapter-sdk`, built with the
  `create_radapter_plugin()` CMake helper. `plugins/test.cpp` is the reference;
  `plugins/ros/` is a full external-style plugin (own CMakeLists, finds rclcpp).

### Instance — the central object

`radapter::Instance` (`src/instance.cpp`, `src/instance_impl.hpp`) owns **one `lua_State`**
and the live set of `Worker`s. On construction it opens the Lua libs, registers the global
Lua API, loads the embedded scripts, then calls every entry in `builtin::workers::all`
(the `_all[]` array in `src/builtin.cpp`: `test, modbus, websocket, redis, sql, serial,
can, cyphal, process, local, mqtt, http`) to register built-in workers. `Instance::FromLua(L)` recovers the instance
from any `lua_State` via a registry lightuserdata key. Shutdown is cooperative: it emits
`ShutdownRequest`, waits for each worker's `ShutdownDone` (or a timeout), then
`ShutdownDone`.

Only **fundamental** Lua scripts are embedded: they live in `src/scripts/*.lua`, are
compiled to bytecode by the `radapter-luac` host tool, and packed by the `radapter-embed`
tool (`src/embed/embed_tool.cpp`, zstd) into one bundle linked in as `.S` `.incbin` (Unix) or an
RCDATA resource (Windows) — `src/embed/embedded.cpp` reads it via `embedded::Find(name)`.
Under JIT/cross builds the scripts ship as source; a cross build needs a host-built
`radapter-embed` via `-DRADAPTER_EMBED_TOOL=<path>`.
`builtins.lua` defines the pipeline primitives; `async.lua` provides the promise
plumbing (`promise:await()` suspends the current fiber; there are no Lua coroutines —
every Lua entry already runs on a fiber); `mobdebug*.lua` is the remote debugger; `socket.lua` is luasocket glue;
`declare.lua` is the declarative config builder, registered in `package.preload` so
`require "declare"` returns it (`check`/`build`/`load`/`save` — see `definitions.lua`).
Other project modules are **not** embedded — they live next to the project that uses them
and are `require`d from disk: `EvalFile` prepends the running script's directory to
`package.path`, so a script resolves sibling modules.

**No QML is embedded.** Reusable QML components live with the project/example that uses
them and resolve by **same-directory** lookup — sibling `.qml` files are usable as types
without any import (no `qmldir`, no `qrc:/`). `projects/scada/` holds the schema-driven
configurator (its QML + the runner Lua); `examples/modbus/` holds `ModbusTable`
and the Modbus demos. Load a project's window from Lua with `QML { url = "./Foo.qml" }`.

The GUI worker (`plugins/gui/gui.cpp`) exposes a `radapter` context object whose
`radapter.model` is the root of a tree of `GuiModel` nodes (a `QQmlPropertyMap` subclass).
Both data channels map onto the worker's `OnMsg`/`SendMsg` and are **scoped to a node's path
in the tree** (the root node's path is empty → flat messages):
- **State** — `view { ... }` / `pipe(src, view)` merges into the node's properties via
  `applyIncoming` (C++ `insert`, so no echo) and fires the node's `received(msg)` signal.
  `model.branch("regs")` gets/creates a nested node; `model[key]` is a reactive value.
  `model.defaults({ key = value, ... })` (called once, `Component.onCompleted`) inserts the
  keys the node does not have yet — nested maps become child nodes, and a key a QML read
  already created with an invalid value still counts as missing — so bindings read
  `model.key` directly instead of an `ensure(key)` list plus `model && model.x ? … : d`
  guards (`ensure(key)` still exists for a single key). Defaults are remembered: the node
  re-applies them after `view:reset(state)`, which clears its state (child nodes are
  emptied, not dropped) and applies `state` (load another project). A QML write to a key
  goes through
  `updateValue`, which auto-emits the change wrapped in the node's path (a write to the `regs`
  node's `enable` emits `{regs={enable=..}}`) — symmetric with `pipe(src, wrap("regs"), view)`
  / `pipe(view, unwrap("regs"), src)`. Bind `model[key]` and let edits emit automatically (no
  manual send). `ModbusTable` takes its node via `model:` and binds `model[name]` per row —
  no holders, no delegate routing.
- **Lists** — `model.rows(field [, keyField])` returns one stable `QAbstractListModel` per
  field, fed by the array (or map) the node holds under that name: the row fields are the
  roles, a scalar becomes the `value` role, and a map input turns each map key into a row
  (and into a `key` field when the row has none). With `keyField` the row is identified by
  that field's value across updates — unchanged rows are only `dataChanged`, added/removed
  rows are `rowsInserted`/`rowsRemoved`, so a delegate under the operator's finger stays
  alive; a duplicate key logs a warning and the last row wins, a reordered set resets the
  model. QML asks a model for its roles once, so they are fixed by the first push: a
  field no row had back then is warned about and ignored. Without `keyField`
  the index is the identity. The model owns its field once created: everything pushed
  under it goes through the model (an empty list clears it), `rows()` on a key that
  already arrived as a map adopts that map (the child node it replaces is left orphaned
  and unused), `rows()` again with another `keyField` warns and keeps the first. The
  model is fed from inbound pushes only: a QML whole-field write still emits through
  `updateValue`, a write into a row is the caller's `send`. The browser runtime's
  `Node.rows` returns a plain array instead (its repeater rebuilds) and adds the same
  `key` field.
- **Events** — the second channel: `view:event(payload)` from Lua arrives on the node's
  `event(payload)` signal and never enters the state tree; `branch.send(msg)` goes out and
  `branch.received(msg)` carries state to QML. `send` wraps `msg` in the node's path and
  both signals fire on each node with the inbound sub-message scoped to it, so a nested
  component is addressed correctly without a manual prefix. `radapter.model.send` /
  `radapter.model.received` / `radapter.model.event` (root node) are the flat/global form.
  (It's `send`, not `emit` — `emit` is a reserved Qt macro and can't be a method name.)
- **Functions** — callables cross the bridge in both directions, always as
  promise-returning callables:
  - **Lua → QML**: a Lua function in a message value or in a `QML{}` global property
    arrives in QML as a plain JS function returning a `Promise`: it posts the call to the
    instance loop, runs the Lua closure on a fiber (`LuaFunction::Call`) and resolves with
    the JSON round-trip of the result, or rejects with the Lua error. The closure stays on
    the instance side (`RegisterLuaCall`/`InvokeLuaCall` in `plugins/gui/bridge.cpp`); the
    token is released when the JS function is collected (`LuaCallGuard`, a JavaScript-owned
    QObject) or when the instance dies.
  - **QML → Lua**: a JS function in any QML value handed to Lua (`model.send`, a property
    write) crosses as a `JsFnToken` (`PlainVariant` registers the QJSValue on the Qt
    thread) and becomes a Lua callable (`MakeQtCallable` in `bridge.cpp`, built with
    `PushFunction` + `MakeLuaPromiseOn`): calling it runs the JS function on the Qt thread
    — the result may be a value or a promise — and returns an awaitable promise, so the
    Lua side writes `local res, err = fn(x):await()`. The token is released when the Lua
    callable becomes garbage; the JS glue and the pending calls are `UiSession::InvokeJsCall`
    over `JsCallProxy` (`gui_state.cpp`).

A two-way control (CheckBox/TextField/Slider) bound to external state must use a `Binding`
element (or imperative set on change) for its display, because a user interaction
imperatively writes the control's property and **breaks any inline binding** on it — see
`ModbusTable`'s checkbox.

### Workers and the message model

A `Worker` (`include/radapter/worker.hpp`) is a plain C++ object (no `QObject` in the
core — `Signal<T>` lives in `include/radapter/signal.hpp`, a weak `WorkerHandle` replaces
`QPointer`) with one inbound entry point and outbound signals:

- inbound: `virtual void OnMsg(Value const& msg)` — a message arrived for this worker.
- outbound: `SendMsg` / `SendMsgField(key, v)` (data channel) and `SendEvent` /
  `SendEventField(key, v)` (event channel). The `*Field` variants wrap the value in a
  single-key map. In Lua, the data channel feeds the worker's normal listeners; the event
  channel feeds `worker.events` (see `radWorkerEvents` / `worker_index` in `src/workers/worker.cpp`).
- lifecycle: `Destroy()` emits `sigShutdownDone`, which schedules the worker's deletion on
  the loop (`Instance::_scheduleWorkerDelete`); `shutdown()` returns a future that settles
  once the worker is deleted. `sigSendMsg`/`sigSendEvent` are `Signal<void(Value const&)>`
  members; slots are connected with `sig.connect(fn)` and run synchronously on emit.

Messages are `radapter::Value` (`include/radapter/value.hpp`, `src/value.cpp`): a handle
to a Lua value (a registry ref, tied to the instance's `lua_State`) — typically a Lua
table, which reaches listeners as the same table (zero copy). `Value` converts to native
types on demand via `v.get<T>()` (`bool`, integers, `double`, `string`, `string_view`,
`Bytes`, `vector<T>`, `map<string,T>`, `optional<T>`); `v.Get(key)` / `v.At(i)` /
`v.Fields()` / `v.Items()` / `v.Set(key, v)` / `v.Append(v)` walk tables. `Value::Map(L)`
and `Value::List(L)` make new tables, `Value::From(L, x)` pushes a native value.
`include/radapter/json.hpp` bridges `Value` and `json_view` (`JsonOf`, `ToJson`,
`FromJson`, `ParseJson`). Binary data is `radapter::Bytes` (the `bytes` Lua userdata).
`include/radapter/utils.hpp` also exposes `BuildCliArgs`, `RandomUuid`, `PluginSearchDirs`
and the `radapter::Url` parser.

`Instance` exposes the state as its first public member `lua_State* _L` and is implicitly
convertible to `lua_State*`; `LuaState()` returns the same. The GUI-only
`ToQVariant(Value)` / `FromQVariant(L, QVariant)` bridge lives in
`plugins/gui/qt_bridge.cpp` (`plugins/gui/qt_bridge.hpp` for the Qt config types); the headless build never compiles it.

**Pipelines are pure Lua** (`src/scripts/builtins.lua`):
- `pipe(a, b, c)` subscribes each target to the previous one's listener list and returns
  the first. Plain Lua functions are auto-wrapped (`wrap_func`); their return value, if
  non-nil, is forwarded downstream.
- `on(worker, "field", handler)` unwraps a message field before the handler.
- `wrap(key)` / `unwrap(key)` build map-wrapping/unwrapping transformers (path syntax like
  `"a:b:[2]"`, custom separators supported — see `get`/`set` and `tests/basic.lua`).
- Calling a worker value like `ws{...}` sends it a message (`__call` → `OnMsg`).
- `make_service(request, response[, timeout])` builds request/response correlation by id
  on top of pipes.

### Registering a worker

Workers are bound to Lua globals by name:

```cpp
inst->RegisterWorker<MyWorker>("MyWorker", { {"Call", AsExtraMethod<&MyWorker::Call>} });
inst->RegisterSchema<MyConfig>("MyWorker");   // feeds --schema
```

A worker class must derive from `Worker` and be constructible from `(config, Instance*)`
(see `if_valid_worker`). `WorkerArguments` implicitly converts to any config type via
`ParseAs<T>`, so a constructor taking the config struct directly works; the first Lua call
argument becomes the config. `ExtraMethods` become callable methods on the Lua worker
object (`worker:Call(...)`); `AsExtraMethod<&Cls::m>` adapts a member whose parameters
are parsed positionally from the call arguments (a `vector<Value> const&` parameter
receives the whole argument list; returning `Value` returns it as-is). Also available:
`RegisterFunc` (plain Lua function, e.g. `TcpModbusDevice` is a factory function not a
worker) and `RegisterGlobal`.

**Builtin plugins** are compiled into `radapter-sdk` and initialized during `Instance`
construction: a source under `src/plugin/sql/<name>/` (a directory) or
`src/plugin/can/<name>.cpp` (flat) defined with `RADAPTER_BUILTIN_PLUGIN(name)`
(`worker.hpp`) registers its backends there (SQL: `RegisterSqlBackend`, CAN:
`RegisterCanBackend` — `include/radapter/sql.hpp`, `include/radapter/can.hpp`). CMake
generates `_info/builtin_plugins.cpp` from the
`RADAPTER_SQL_PLUGINS` / `RADAPTER_CAN_PLUGINS` lists; unselected plugins are never
compiled. External plugins register backends the same way from their
`RADAPTER_PLUGIN` initializer.

In a plugin, use the `RADAPTER_PLUGIN(plugin, name)` macro (`worker.hpp`; the category —
the plugin type — defaults to `radapter`, `RADAPTER_PLUGIN_CATEGORY(plugin, name, type)`
names `gui`/`sql`); its body
is the `Initialize(Instance*, vector<Value> args)` implementation where you call
`RegisterWorker`/etc. The macro exports the C-ABI entry `radapter_plugin_entry(Instance*,
Value const*, size_t)` with `RADAPTER_PLUGIN_EXPORT` (dllexport on Win32 — `RADAPTER_API`
would be dllimport there) and checks `Instance::PluginCompatabilityVersion()` (the minor
version) against `radapter::VerMinor`. It also defines the plugin descriptor
(`radapter_plugin_meta`, a `radapter::PluginMeta` with name/category/arch/minor_version —
see `plugin_meta.hpp`), readable from the file bytes without loading the library:
`plugin_meta(path)` and `find_plugin(type [, name])` in Lua, `TryReadPluginMeta` /
`FindPlugin`/`FindPlugins` in C++. The **category is the plugin type**: `gui` for the Qt
GUI plugins (`radapter_qt5`, `radapter_qt6`), `sql`
for SQL backends (`radapter_pq`), `radapter` for the generic worker plugins
(`radapter_ros`, `radapter_test_plugin`, custom ones) — `RADAPTER_PLUGIN_CATEGORY` names
it, `RADAPTER_PLUGIN` defaults to `radapter`. Discovery walks plugin files with the
library extension, reads their metadata and matches type or name (most lookups;
`find_plugin(type, name)` matches both): `FindPlugins(log, category, name)` returns every
candidate — compiled-in ones first, then file paths sorted by file name descending — and
`FindPlugin` is its first entry. The `PluginLog` callback is the logging contract: the
lookup functions take it as their first, required argument; `PluginLogToInstance(inst)`
routes through the instance's `plugins` category (filtered by its global/per-category
levels) and `PluginLogToStderr(level)` writes the same log line format to stderr for
callers without an Instance yet (the executable resolving the GUI plugin before any
instance exists). Both filter the same way from `DefaultLogLevel` (`logs.hpp`), and
`--log-level` configures the stderr logger and the Instance together. The minor version
and the architecture
(`Arch`/`RADAPTER_ARCH_STR` in the generated `_info/radapter_info.hpp`, from
`CMAKE_SYSTEM_PROCESSOR`) are the ABI contract: `find_plugin` skips plugins of another arch
or minor, `load_plugin` rejects them before opening the library. Lua loads it with
`load_plugin("path/to/lib")`: `dlopen`/`LoadLibrary` over a candidate list (short name:
compiled-in plugins by metadata name, then plugin files in the search dirs whose metadata
carries that name, then `RADAPTER_PLUGIN_DIR`, `;`-separated `RADAPTER_PLUGIN_DIRS`, exe
dir, exe dir/plugins, `/usr/lib/radapter/plugins`, then the bare name via the loader's
own paths; with the platform `lib<name>.so`/`<name>.dll` form when the name has no
extension). Handles are never `dlclose`d — the loader may hand back an already-loaded
library of the same soname. `radapter --plugin-dirs` prints the directories; resolution
attempts are debug-logged under the `plugin` category.

With `RADAPTER_STATIC_PLUGINS` the plugin is compiled into the executable as well (the
default list is `pq;test` in a shared-SDK build and `pq;test;gui` in a static build):
`RADAPTER_PLUGIN` emits a `StaticPluginRegistration` under `RADAPTER_STATIC_PLUGIN` (no
exported meta/entry symbols, several plugins share the binary), the SDK registry
(`src/plugin/static_plugins.cpp`) serves `load_plugin`, `find_plugin` (returns the plugin
name) and `plugin_meta(name)` in memory, and `OpenPluginLibrary`/`PluginLibrarySymbol`
resolve named symbols registered with `RegisterStaticPluginSymbol` (`RADAPTER_PLUGIN_SYMBOL`,
used for `radapter_gui_driver`). The registry is consulted before runtime files, so a
shared-SDK build loads external `.so` plugins exactly as before.

### HTTP: HttpServer, Lua routes and QML pages

`HttpServer` (`src/workers/httpserver/`) is HTTP/1.1 on `QTcpServer`, parsed by **llhttp**
(`deps/CMakeLists.txt` builds it from source, 9.4.4 — the parser Node.js uses, so no Qt
HTTP module is involved). The grammar, not a scan for `\r\n\r\n`, frames the messages:
keep-alive, request pipelining, chunked request bodies, and a HEAD reply carrying the
entity's `Content-Length` with no body. Limits are `max_header_kb` (64 → 431) and
`max_body_kb` (8192 → 413), a malformed message answers 400, all three close the
connection; an idle keep-alive connection is dropped after 30 s. Static files come from
`root` (index fallback, content types, `..` traversal refused, GET/HEAD only, 405
otherwise) plus Lua routes — `root` is optional, a routes-only server is legal.

```lua
local http = HttpServer { port = 8080, root = "/srv/site" }
http:Route("/api/state", function(req)          -- exact path
    return { status = 200, content_type = "application/json",
             body = json_encode({ method = req.method, query = req.query }) }
end)
http:Route("/app/", my_handler)                 -- a trailing '/' makes it a prefix
```

A Lua handler receives `{method, path, url, query, headers, body}` and returns a string
(200 text/plain) or `{status, headers, content_type, body}`. It runs synchronously on the
loop thread through `CallLuaSync` (a fresh fiber per request) — a handler that `await`s
never completes and the call raises. Requests no route claims fall through to the static
root (404 when there is none).

**A blocking call in Lua starves the server.** Scripts run on the event loop thread (the
fibers are cooperative), so a blocking lua-socket `receive`/`connect` while this process
also serves HTTP stops the loop and the request is never answered. Raw-protocol checks
use a non-blocking socket with `sleep()` polling — see `tests/httpserver.lua`.

The second argument may also be a native handler implementing `radapter::http::Handler`
(`include/radapter/http_handler.hpp`). The `QmlPage` worker provides one:

```lua
local page = QmlPage { url = "ui/Panel.qml", hub = 6082 }
http:Route("/", page:CreateHttpHandler())       -- serves that QML as a browser page
```

`QmlPage` needs no GUI: it never instantiates QML, it only compiles the file with the
engine's qmlcore (no Qt at all), so a headless build serves the same page the desktop
windows are built from. The handler serves `/` (bootstrap page — `<title>` from `title`,
and with `hub` set the page opens the json view hub on its own hostname), `/app.js` (the
compiled component) and `/qmlcore/runtime.js` (the JS runtime — in the embedded bundle,
never a file on disk). The runtime gives the page the same `model` contract the desktop
windows get from the GuiModel (`model.params`, `model.send(msg)`), plus
`__qc.connect(url)` for the hub, so one QML source can run as a desktop window and as a
browser page.

A relative `url` (and `theme`) of a QML worker resolves against the Lua script that
constructed it — its file's directory, or its URL when the script was loaded over HTTP
(the `QML` worker loads that URL; `QmlPage` reads local files only) — not the working
directory; the same rule applies to the `QML` worker's inline-source base.
`Instance::CurrentScriptSource()` reads the calling Lua frame (`@path` or `@http://…`),
`ResolveScriptPath()` and `IsUrl()` (`include/radapter/utils.hpp`) do the resolution for
a given source; both are public SDK API for other workers that take paths.

`src/qmlcore/` is the C++ QML-to-JS compiler — inspired by pureqml/qmlcore, whose Python
toolchain the web UI used; this one covers the shared subset and needs no external build
step. Lexer → parser → AST → one JS factory per component: `__qc.el` builds the tree,
`__qc.bind(node, key, fn, deps)` is a one-way binding that re-evaluates when a dependency
changes, `__qc.signal`/`__qc.on` carry signals, and bare property reads are qualified with
the enclosing node. `tests/qmlcore.cpp` (the `qmlcore_test` target) covers the compiler;
`tests/qml_http.lua` the served page (GUI builds only — the script skips itself headless).

`CompilePage(path)` compiles a page **and every component it reaches through
`import "<dir>"`** (recursively, each file named after itself), so a page reuses the shared
`ui/` sources the desktop windows import with plain Qt Quick. The subset is the one both
accept — verified by loading one file in `qmlscene` and serving the same file to a browser:

- elements, ids (component-scoped, registered with `__qc.ids`), typed/`readonly`
  properties, `property alias name: id.prop`, signals, functions, `Component.onCompleted`
  (deferred until the tree is attached), dotted property names (`font.pixelSize`,
  `anchors.fill`);
- **anchors** — `fill`/`centerIn`/`top`/`bottom`/`left`/`right`/`verticalCenter`/
  `horizontalCenter` with margins, naming `parent` or a **sibling by id**; the runtime
  emulates QML's absolute layout (it does *not* use DOM flow), lays a tree out in passes
  and resolves auto-sized items (a `Text`'s measured width) after measuring;
- **Row/Column** with `spacing` and implicit size, `Flickable`/`ScrollView` (a scrolling
  box), `Repeater` + `ListModel` (`clear`/`append`/`rows`, role properties and `index` on
  the delegate root, a `delegate: Type { … }` compiles into a component factory);
- `Text`, `TextInput` (`enabled`, `textEdited`, `accepted`, alignment enums), `Image`,
  `MouseArea` (`pressed`, `mouseX/Y`, `containsMouse` with `hoverEnabled`,
  `positionChanged`/`clicked`/`wheel`), `Canvas` (`onPaint` + `getContext("2d")`, exactly
  like Qt Quick's canvas, so a chart's paint code is shared as well);
- bindings are **lazy** (a component is constructed before its parent hands it properties),
  a notification never forces an un-evaluated binding, an imperative write breaks the
  binding, and a NaN-valued binding counts as unchanged (otherwise `width: a - b` before
  the geometry resolves would loop forever).

`tests/qml_ui.lua` in the GUI repo compiles the shared `ui/` tree through `QmlPage` and
checks the components, the delegate factory and the anchor markers.

### MQTT: `MqttClient` and `MqttServer`

`MqttClient` (`src/workers/mqtt/mqtt.cpp`) wraps libmosquitto, built from the mosquitto
sources as a minimal static `radapter::mqtt` target in `deps/CMakeLists.txt` (the broker
is a separate daemon, not a library — only the client half is compiled; its headers stay
private to the worker, no public SDK header includes them). It drives the client without
threads: the mosquitto socket is watched with `Loop::StartPoll`, `mosquitto_loop_read`/
`loop_write` run from the poll callback, `mosquitto_loop_misc` from a 1 s timer, and
reconnects arm `Backoff` timers. MQTT 3.1.1 and 5 are both supported (`version`). Messages
are topic-keyed like the ROS2 plugin: publish `{ [topic] = payload }` to a worker, inbound
is `{ [topic] = payload }` with an optional per-filter `handler(payload)`; payload codec
is per worker/filter/topic (`json` | `text` | `bytes`, json via `wire.hpp`); `Publish`/
`Subscribe`/`Unsubscribe` return promises (or take a callback).

`MqttServer` (`src/workers/mqtt/mqtt_server.cpp`) is a broker for the same message model:
the sans-I/O MQTT state machine of the header-only **async_mqtt** package
(`rv_connection<role::server>` with `protocol_version::undetermined`, so 3.1.1 and 5 are
negotiated from CONNECT) driven over its own libuv TCP listener — `recv(std::istream&)`
feeds the bytes read from the socket, event::send buffers the reply, timer events drive
the keep-alive timer via `Loop::StartTimer`. It routes SUBSCRIBE/PUBLISH/UNSUBSCRIBE with
`+`/`#` matching (`mosquitto_topic_matches_sub`), keeps retained messages per topic (an
empty payload clears one), delivers the will on an aborted connection, takes over a
duplicate client id, and checks the optional `users` map and `max_clients`. The same
`common.hpp` holds the payload codecs and `PubConfig` shared by both workers.
`async_mqtt` is fetched header-only from CPM in `deps/CMakeLists.txt` (Boost 1.0); the
Boost include glob covers `libs/numeric/*/include` as well because async_mqtt uses
`boost/numeric/conversion`.

Tests: `tests/mqtt.lua` runs `MqttClient` against the system **mosquitto** daemon
(`tests/mocks/mqtt_broker.py` writes its config and prints READY; skipped when mosquitto
is not installed), `tests/mqtt_server.lua` runs `MqttServer` in loopback against
`MqttClient` (3.1.1 and 5), and `tests/mqtt_server_cli.lua` runs `MqttServer` against
the mosquitto command-line clients (`mosquitto_pub`/`mosquitto_sub`; skipped when they are
not installed). The CI `test` job installs `mosquitto` and `mosquitto-clients`.

### Config / schema system (`include/radapter/config.hpp`)

Config structs are plain structs annotated with the `describe` reflection library:
`RAD_DESCRIBE(Type)` + `RAD_MEMBER(field)` (enums use `RAD_ENUM` / `MEMBER`). Three parallel
template families drive everything off that reflection:

- `Parse(out, Value const&, frame)` — validate + convert incoming config. On mismatch it
  `Raise`s with a `TraceFrame` path (e.g. `ModbusMaster.registers.holding...`).
- `Dump(in, Value&)` — serialize back into a `Value` that carries the Lua state.
- `PopulateSchema(in, Value&)` — produce the human-readable `--schema` description.

Config fields are std types: `string` (utf8), `Bytes`, `vector<T>`, `map<string,T>`
(not QString/QVariant).

Field wrappers: `WithDefault<T>` (has a default, schema shows `[has_default]`),
`std::optional<T>` / `OptionalPtr<T>` (`[optional]`), `vector<T>`, `map<K,T>`, tuples, and
nested described structs all compose recursively.

### Async, values, and Lua interop

- **Fibers**: every entry into Lua (top-level chunk, worker listeners, timers) runs on a
  `FiberPool` fiber (`src/fibers.cpp`) with its own Lua thread and a Boost.Context
  guarded stack (`boost::context::protected_fixedsize_stack`, 4MiB; no custom stack
  allocation anywhere). Fibers park at C++ level inside `promise:await()` — there are no
  Lua coroutines. The first 8 fibers are pooled for reuse; demand beyond that gets
  transient fibers whose stacks are freed when their entry completes, so concurrent
  awaits are unbounded. At teardown `FiberPool::stop(timeout)` pumps the event loop until
  every entry parked and unwinds the ones that outlast the budget. `radapter::RunOnLoop`
  (`include/radapter/async_helpers.hpp`) runs `op` on the instance's loop thread through the
  event loop; from a fiber the caller parks until the op completes. Nothing in the tree uses
  it any more: Qt lives on the main thread, so a Lua-facing method that touches Qt goes
  through `CallQtSync`, which runs the op on that thread (V4's stack check is satisfied
  there) and parks the fiber until the answer is posted back.
- **Qt runs on the main thread, the engine on its own**: in `--gui` mode `QApplication`
  and every QQuickWindow own the main thread while the `Instance`'s uv loop (Lua, fibers,
  workers, the reload loop) has a `std::thread` of its own; without `--gui` there is no
  Qt and the uv loop stays on the main thread. The two talk only through messages
  (`plugins/gui/bridge.{hpp,cpp}`). From Lua a Qt call looks synchronous: `CallQtSync`
  posts the task to the Qt thread with `PostQt` (`QMetaObject::invokeMethod`, queued) and
  parks the fiber on a `fut::Promise`; the Qt thread fulfils it and the continuation comes
  back through `Loop::Executor()` (a `fut::Executor` backed by `Loop::Post`), so the fiber
  always resumes on the loop thread. Nothing Lua-backed may cross the boundary: values are
  converted to plain `QVariant` data on the instance thread (`ToQVariant`) and back
  (`FromQVariant`), and a callable crosses as a token — `LuaFnToken` (Lua → QML) or
  `JsFnToken` (QML → Lua) — which the other side resolves against a per-session registry
  and releases when the resulting function is garbage-collected.
- **Loop** (`include/radapter/loop.hpp`, `src/loop.cpp`): the instance's libuv loop.
  Timers, polls, signal handlers and posted callbacks are addressed by id; libuv stays
  behind the pimpl (`LoopAccess`/`UvLoop` in `src/uv.hpp` for engine code, and
  `BackendFd()`/`BackendTimeout()` for a host event loop such as the GUI plugin's).
  **`uv_run` is not reentrant — never pump it from inside a loop callback.** Callbacks of
  timers/polls/signals run inside `uv_run`, so `Loop::Run`/`RunOnce` raise when called
  from one; posted callbacks are drained *after* `uv_run` returns, so a posted callback
  (e.g. the shutdown sequence) may call `Loop::Run` and wait for events. From a callback,
  schedule the work with `Post()` or call `Loop::Stop()` and let the driver loop go on.
  Every reconnect (redis, modbus, websocket, local IPC, mqtt, the pq SQL backend) arms its
  retry timer with `radapter::Backoff` (`include/radapter/backoff.hpp`): the configured
  `reconnect_timeout` (`reconnect_timeout_ms` on modbus) is the first delay, each further
  failure doubles it up to 30 s, and a successful connection calls `Reset()` — do not
  re-derive that policy per worker.
- `LuaValue` / `LuaUserData` (`include/radapter/value.hpp`) are RAII handles to Lua
  registry refs. `LuaFunction` (`function.hpp`) wraps a callable Lua value: `Call(args)`
  returns a `fut::Future`, `Call(args, onError)` calls on a fiber without waiting and
  reports an error (traceback) to `onError`.
- `async_helpers.hpp` bridges C++ `fut::Future`s to Lua: `MakeLuaPromise` /
  `ResolveLuaCallback` turn a future into a Lua promise. Workers like Redis
  expose async ops this way (`cache:Exec("GET test"):await()` in `tests/redis.lua`).

## Conventions

- **`definitions.lua`** is the Lua LSP type stub for the entire radapter public API. Keep it
  up to date before committing: any new worker, extra method, global function, or worker
  field exposed to Lua must have a corresponding entry there. The file is embedded into
  the SDK as source text (`radapter::Definitions()` in `include/radapter/utils.hpp`) and
  `radapter --definitions` prints it.

- **Comments are forbidden.** This covers C++, Lua, QML, JS and CMake alike. No
  what-the-code-does lines, no file/module/class headers, no doc blocks, no section banners
  (`// ── Tree ───`), no provenance or history ("previously", "now", "was fixed", "moved
  from"), no TODOs without an issue, no commented-out code (git remembers it). A comment is
  a line every future reader pays for and that goes stale the moment the code moves —
  well-named identifiers and small functions say the same thing for free.
  The only exception is **one** short line that stops a future reader from "fixing" a
  non-obvious invariant, hidden constraint or workaround for a specific bug. Nothing else.
  `definitions.lua` (`---@class`/`---@field`) is the API contract for the LSP and is
  required; `examples/` may carry a short usage header (how to run it, what it shows) and
  nothing inline. When editing a file, delete every comment you touch.

- Logging: `worker->Info/Warn/Error/Debug("fmt {}", args)` (fmtlib syntax) or
  `inst->Info(category, ...)`. From Lua: `log.info(...)`, `log "msg"`, `log.set_level(...)`,
  `log.set_handler(fn)`.
- Raise errors in SDK/worker code with `radapter::Raise("msg {}", x)` (throws
  `std::runtime_error`, caught at the eval boundary) — don't return error codes.
- Use `fut::MoveFunc` (move-only) instead of `std::function` for callbacks that are not
  copied; keep `std::function` only where the callable is genuinely copied (e.g.
  `Signal::Slot`, modbus state subscribers, anything captured per post).
- **Fail fast; don't silence the unexpected.** Don't add defensive `if (x == null) …`
  guards or `x || default` fallbacks for conditions that shouldn't happen — they hide bugs
  behind plausible-looking output. Let it crash, or assert/`Raise` with a clear message.
  Only guard inputs that are *legitimately* optional, and then handle them explicitly
  (not by coalescing to a silent default). This applies to Lua/QML too (e.g. don't paper
  over an `undefined` that means a caller passed the wrong thing).
- The SDK hides symbols by default (`-fvisibility=hidden`); anything crossing the
  shared-lib boundary must be marked `RADAPTER_API`.
- `src/**/*.cpp|*.hpp` are globbed with `CONFIGURE_DEPENDS`. Adding a built-in worker means:
  new dir under `src/workers/`, declare its `builtin::workers::<name>(Instance*)` init in
  `src/builtin.hpp`, and add it to `_all[]` in `src/builtin.cpp`.
- `src/workers/binary_worker.{hpp,cpp}` is a shared base for framed binary protocols (SLIP
  framing, msgpack, optional CRC) and for line protocols (`framing = "line"` splits on
  `\n`, `protocol = "text"` hands each line to Lua as a string, a sent string is
  terminated with `\n`) — reuse it for new serial/socket binary workers.

## Git workflow

After reaching a working functional checkpoint (e.g. a new config field added and at least
minimally exercised, a bug fixed and verified, a feature complete end-to-end), create a
commit automatically without waiting to be asked.

Commit message style: one short subject line (≤72 chars), optionally one small paragraph of
body if the motivation isn't obvious from the subject. Do not list minor incidental fixes
(typos, braces, accessor corrections) — only the meaningful change warrants mention. Err on
the side of terseness.
