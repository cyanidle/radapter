# radapter

**NodeJS-style plumbing for industrial/embedded integration.**  
Wire together Modbus, WebSocket, Redis, SQL, Serial, CAN, and QML GUI using short Lua scripts — with schema validation, async/await, remote interactive debugging, and hot-reload.

## Why

Integrating industrial devices usually means writing a full application: connect the device, parse the protocol, convert data, push it somewhere, repeat. radapter turns that into a pipeline:

```lua
local dev = TcpModbusDevice { host = "192.168.1.10", port = 502 }

local plc = ModbusMaster {
    device = dev, slave_id = 1,
    registers = {
        holding = {
            ["pump:speed"]  = { index = 3, type = "float32" },
            ["pump:status"] = { index = 1 },
        },
    },
}

local ws = WebsocketServer { port = 8080 }

pipe(plc, ws)   -- register changes → all WebSocket clients as JSON
pipe(ws, plc)   -- commands from clients → Modbus writes
```

The engine validates config, maps registers to named fields, and serializes messages.
`pipe` accepts any mix of workers and plain Lua functions; return a value to forward it downstream.

## Built-in workers

| Worker | What it does |
|---|---|
| `TcpModbusDevice` / `ModbusMaster` | Modbus TCP master with named register mapping |
| `WebsocketServer` / `WebsocketClient` | JSON or msgpack, broadcast or per-client routing |
| `RedisCache` / `RedisStream` | Hash key sync and stream append |
| `Sql` | SQLite / MySQL / PostgreSQL / ODBC |
| `Serial` | Serial port, optional SLIP framing + msgpack |
| `QML` | QML window as a bidirectional pipeline worker |
| `CanMaster` / `CyphalMaster` | CAN/Cyphal frame I/O |

## Lua API highlights

```lua
-- Message routing
pipe(a, b, c)            -- connect workers/functions in sequence
on(worker, "field", fn)  -- unwrap a field before the handler
wrap("key")              -- { v } → { key = { v } }
unwrap("key")            -- { key = { v } } → { v }
filter("key")            -- keep { key = ... }; suppress messages without key
filter("")               -- identity: disable filtering
-- path syntax: "a:b:[2]"  or  "a/b/c" (custom separator)

-- Timers
after(1000, fn)          -- one-shot
each(500, fn)            -- repeating

-- Async/await across the event loop (every Lua entry runs on a fiber,
-- so any function can await directly - no callbacks required)
local rows, err = sql:Exec("SELECT * FROM users LIMIT 10"):await()

-- Request/response correlation
local call = make_service(req_worker, resp_worker, timeout_ms)
call({ amount = 100 }, function(res, err) ... end)

-- Custom workers in pure Lua
local my_worker = create_worker(function(self, msg)
    notify_all(self, transform(msg))
end)

-- Inline QML (no separate file needed)
local view = QML[[ Window { visible: true; ... } ]]
```

## Build

```bash
# headless build needs no Qt at all; libpq-dev builds the optional pq SQL plugin
# (skip it with -DRADAPTER_PQ=OFF)
sudo apt install cmake ninja-build build-essential pkg-config libpq-dev

# for the GUI build (RADAPTER_GUI) also — Qt6 or Qt5, the first complete one wins:
sudo apt install qt6-base-dev qt6-declarative-dev qt6-charts-dev \
    qml6-module-qtquick-controls
# or: sudo apt install qtbase5-dev qtdeclarative5-dev

cmake -B build -G Ninja
cmake --build build -j $(nproc)

build/bin/radapter tests/smoke.lua   # smoke test (self-checking, no hardware needed)
```

Set `CPM_SOURCE_CACHE=$HOME/.cache/CPM` to cache dependencies across builds.

Code coverage of the test suite (Clang source-based, needs `llvm-profdata` and
`llvm-cov`):

```bash
scripts/coverage.sh                  # configure build-coverage/, ctest, report in out/coverage/
scripts/coverage.sh -R sql           # extra arguments go to ctest
```

It writes `out/coverage/summary.txt` (per-file line coverage), `lcov.info` and an
HTML report in `out/coverage/html/`. The underlying switch is
`-D RADAPTER_COVERAGE=ON` (not with `RADAPTER_MUSL`).

TLS is fetched and built in-tree as a slim AWS-LC when the system OpenSSL is not
found. `RADAPTER_PREFER_SYSTEM_LIBS` defaults to `ON`: an installed OpenSSL (needs
`libssl-dev`) and the other installed CPM dependencies are used when present, and a
missing library still falls back to the fetched copy. Pass
`-D RADAPTER_PREFER_SYSTEM_LIBS=OFF` to always build the dependencies from source.

GUI support is detected, not assumed: `RADAPTER_GUI` defaults to `AUTO`, and the plain
configure above builds with GUI when a complete Qt GUI development installation is found
(Qt6 first, then Qt5) and headless otherwise. The plugin is named after the Qt it was
built against — `radapter_qt6` or `radapter_qt5` — and both share the `gui` category, so
they can be installed side by side and `--gui` loads the first one that works
(`--gui-plugin <name>` picks one explicitly). Every configure reports the outcome, e.g.

```
-- radapter: RADAPTER_GUI=AUTO -> GUI build (radapter_qt6; Qt6: found)
-- radapter: RADAPTER_GUI=AUTO -> headless build (Qt6: missing Gui Qml Quick Widgets, Qt5: missing ...)
```

`-D RADAPTER_GUI=ON` requires the Qt GUI packages and fails the configure naming the
missing components; `-D RADAPTER_GUI=OFF` forces a headless build even when they are
present. To build the plugin against Qt5 on a machine that also has Qt6, pass
`-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON`.

`scripts/packages.sh static-native` builds the fully static executables
(linux-x86_64, linux-aarch64) into `out/{amd64,aarch64}/radapter` — see
[Static builds](#static-builds) and [Distributions](#distributions).

SQL and CAN backends are builtin plugins linked statically into `radapter-sdk`. Configure
which ones to include with semicolon-separated lists:

- `-D RADAPTER_SQL_PLUGINS="sqlite"` (default: `sqlite`)
- `-D RADAPTER_CAN_PLUGINS="virtualcan;socketcan;slcan"` (default: all)

Excluded plugins are not compiled and their dependencies (sqlite3) are not required.
libpq is its own plugin (`plugins/pq`, `-D RADAPTER_PQ=ON` — the default): compiled into
the executable with the other stock plugins, a runtime plugin when `pq` is left out of
`RADAPTER_STATIC_PLUGINS`.
Runtime (`load_plugin`) plugins can register extra backends with
`radapter::RegisterSqlBackend` / `radapter::RegisterCanBackend`
(`include/radapter/sql.hpp`, `include/radapter/can.hpp`). A plugin that talks to a
serial device on the instance's loop uses `radapter::SerialPort`
(`include/radapter/serial_port.hpp`), the same termios/uv implementation the `Serial` and
`Modbus` workers use. It opens the port exclusively by default (`Options::exclusive`, the
`exclusive` config key of `Serial` and Modbus RTU devices): a port another process already
holds fails with `... is already in use by another process`, since two readers would split
each other's bytes. Pass `exclusive = false` to share a device on purpose.

The `--gui`, `--gui-no-auto-quit`, `--gui-plugin`, `--gui-record` and `--gui-replay` flags
are accepted by every build, but a headless one rejects them with an error saying so.

## Distributions

The distribution binaries are built in Docker by `scripts/packages.sh`
(`PLATFORMS="amd64 arm64"`, `TARGETS="static gui libpq"`) and published by the
`Distributions` GitHub workflow (`.github/workflows/distributions.yml`). A push
to `main` runs the tests on the host build and a test build of every
distribution binary without artifacts; a `v*` tag runs the same tests, uploads
the binaries as a workflow artifact and publishes them in a GitHub release
(failing tests block the release). The tag has to match
`project(radapter VERSION ...)` in CMakeLists.txt; `scripts/release.sh [X.Y.Z]`
bumps the version (default: current patch + 1), commits on `main`, tags
`v<version>` and pushes both. One matrix job per
target and architecture; the Docker layer cache and the CPM source cache are
kept in the GitHub Actions cache (`DOCKER_CACHE=gha`). A `windows` job runs beside
the hosted tests on every build (`windows-2022`, conan + WiX 5, Qt 6 and LuaJIT
built from conan sources, the conan cache kept in the Actions cache): it runs
`scripts/build-windows.ps1 -Pack` and, on a tag, adds the MSI to the same release. The files land in `out/`
directly under their release names, unstripped:

| Artifact | Contents | Build environment |
|---|---|---|
| `radapter-linux-x86_64`, `radapter-linux-aarch64` | fully static executable (musl + Alpine static libstdc++ + solo, static-pie, mimalloc) | `scripts/Dockerfile.static` (ubuntu:24.04, clang 21) |
| `libradapter_qt6-linux-x86_64.so`, `libradapter_qt6-linux-aarch64.so`, `libradapter_qt5-linux-x86_64.so`, `libradapter_qt5-linux-aarch64.so` | Qt GUI runtime plugins (Qt6 and Qt5) | `scripts/Dockerfile.gui` (qt6: ubuntu:22.04, glibc 2.35, Qt 6.2; qt5: ubuntu:20.04, glibc 2.31, Qt 5.12) |
| `libradapter_pq-linux-x86_64.so`, `libradapter_pq-linux-aarch64.so` | libpq SQL backend runtime plugin | `scripts/Dockerfile.libpq` (ubuntu:20.04, glibc 2.31, clang 21 + libstdc++) |
| `radapter-<version>-windows-x86_64.msi` | Windows installer: the engine, SDK, LuaJIT and the MSVC runtime, plus the Qt GUI plugin and its Qt runtime as an optional feature | `scripts/build-windows.ps1 -Pack` (windows-2022, MSVC 2022, conan, WiX 5) |

Plugins are found by the metadata embedded in their file (type, name,
architecture, ABI minor), so the file names are free to carry the distribution
variant; a plugin built for another architecture or ABI is skipped, never loaded.

`radapter` is fully static; the Qt GUI and libpq plugins are glibc DSOs loaded at
runtime through solo. Every plugin is an ordinary glibc DSO: its image builds the shared
SDK (`-DRADAPTER_SDK_ONLY=ON` plus the plugin's option) and links the plugin against it,
so libstdc++/libgcc/libc load from the host like for any glibc library. At load time
solo binds the plugin's SDK symbols to the static executable and its libc symbols
through its glibc bridge; the executable's own musl libc and libstdc++ are never handed
to a plugin.

```bash
scripts/packages.sh                     # all artifacts, amd64 + arm64 -> out/
PLATFORMS=amd64 scripts/packages.sh     # one architecture
APT_MIRROR=http://mirror.yandex.ru/ubuntu APT_PORTS_MIRROR=http://mirror.yandex.ru/ubuntu-ports \
    scripts/packages.sh                 # install from a mirror instead of the Ubuntu archives
```

For local development builds, install with `cmake --install build --prefix /usr`.
A normal glibc build can link `radapter-sdk` dynamically, embed it in your own
executable (`RADAPTER_SDK_ONLY=ON` builds only the SDK), or build plugins against it
(`-D RADAPTER_SDK_ONLY=ON -D RADAPTER_PQ=ON`, or `create_radapter_plugin` when radapter
is a submodule of a plugin project). When using system libraries
(`RADAPTER_PREFER_SYSTEM_LIBS=ON`, the default) the matching runtime packages
(`libssl3t64`, `libpcre2-8-0`, ...) must be installed on the target.

## Running

```bash
build/bin/radapter script.lua                       # run a script
build/bin/radapter --schema                         # print JSON schema of all workers, then exit
build/bin/radapter --watch-dir . script.lua         # hot-reload on file change
build/bin/radapter --watch-dir . --pre-reload "cmake --build build" script.lua  # rebuild before each reload
build/bin/radapter --watch-dir . --pre-reload "cmake --build build" --reload-exec script.lua  # rebuild + restart (picks up embedded QML/scripts)
build/bin/radapter --gui script.lua                 # enable QML worker (exits when the last window closes)
build/bin/radapter --gui-no-auto-quit script.lua # keep running after the last window closes
build/bin/radapter -e 'log.info("hi")'              # inline eval
```

Arguments after the script file are available in Lua as the global `args`. A bare token
stays positional (`args[1]`, `args[2]`, …, in command-line order); a `key=value` token
becomes `args.key` (the key is letters, digits, `-` and `_`, taken literally):

```bash
build/bin/radapter examples/serial/serial.lua /dev/ttyUSB0 baud=115200
# inside the script: args[1] == "/dev/ttyUSB0", args.baud == "115200"
```

A script documents its interface in the comment at the top of the file and reads it
through `get_arg` — a named key or a positional index, plus an optional fallback
(without one a missing argument is an error; pass `nil` for an optional default).
`check_args`, whose keys are the accepted named arguments, rejects typo'd `key=` tokens:

```lua
-- Usage: radapter cart.lua <can-device> [serial=<port>] [lang=ru|en]
--   can-device    Cyphal/CAN bus to drive
--   serial=PORT   bench serial port instead of CAN
--   lang=ru|en    UI language

local device = get_arg(1, "can0")
local serial = get_arg("serial", nil)
local lang   = get_arg("lang", "ru")
check_args { serial = true, lang = true }
```

## Logging

Logs go to stderr, one record per line — `<ISO timestamp>|<D|I|W|E>|<category>| <message>`:

```
2026-09-13T23:12:10.881|E|   TestWorker| Uncaught error:
  src/scripts/async.lua:31: Forced shutdown
  stack traceback:
    [C]: in function '__await_native'
    src/scripts/async.lua:31: in method 'await'
    tests/fibers.lua:30: in upvalue 'await_forever'
```

The category column is padded to the widest category seen so far. Lua stack
tracebacks are re-flowed and their source paths shortened relative to the
working directory.

Output is colored when stderr is a terminal. Two environment variables override
that detection, `CLICOLOR_FORCE` taking precedence over `NO_COLOR`:

- `CLICOLOR_FORCE` — any non-empty value other than `0` forces colors even when
  stderr is redirected to a file or a pipe;
- `NO_COLOR` — any non-empty value disables colors.

`--log-level <D|I|W|E>` (or the long `debug`/`info`/`warn`/`error` names) sets the
level for the whole run before any script code runs; the default is `info`. These are
the same names `log.set_level` takes in Lua, which a script can still use to override
it per category.

## Architecture

radapter is a C++/Qt6 engine with a public SDK (`include/radapter/`). Three ways to extend it:

- **Lua scripts** — the normal path. Wire built-in workers, write transform functions, build pipelines.
- **Native plugins** — compile a separate `.so` against `radapter-sdk` and load at runtime with `load_plugin("path/to/lib.so")`. See `plugins/test.cpp` for the reference pattern.
- **Direct embedding** — link `radapter-sdk` into your own C++ executable and construct `radapter::Instance`.

Config structs are plain C++ structs annotated with `RAD_DESCRIBE`/`RAD_MEMBER`. The engine derives validation, conversion, and `--schema` output from that reflection automatically.

### Native Plugin Lookup

`load_plugin("gaz_nav")` can load `libgaz_nav.so` without a hard-coded path.
Short names (no directory separators) are resolved in this order:

1. A plugin compiled into the executable (`RADAPTER_STATIC_PLUGINS`) whose
   metadata name is the requested one.
2. `RADAPTER_PLUGIN_DIR` (a single directory, highest priority).
3. `RADAPTER_PLUGIN_DIRS` (`;`-separated list, in order).
4. The executable directory.
5. The executable's `plugins` subdirectory.
6. `/usr/lib/radapter/plugins`.
7. The bare file name, resolved by the dynamic loader's own search paths as a
   last resort.

Steps 2–7 try `lib<name>.so` (`<name>.dll`) first; when no plugin file of that
name is found, the plugin libraries (`.so`/`.dll`) in those directories are
inspected for the metadata name instead, so a plugin file with a different file
name still loads by its metadata name.

The platform library prefix and suffix are added when the name has no extension;
`gaz_nav` and `libgaz_nav.so` both work on Linux. Local paths win over
system-wide ones. Absolute paths and relative paths containing directory
separators are used as-is, without the additional fallbacks. Extra Lua arguments
still go to the plugin's `Initialize` method, and loading the same plugin twice
in one instance is an error. Load failures include each attempted candidate and
its error.
`radapter --plugin-dirs` prints the search directories in lookup order and exits;
per-candidate resolution attempts are logged at debug level (category `plugin`).

### Plugin metadata

Every plugin embeds a `radapter::PluginMeta` JSON block (`RADAPTER_PLUGIN_META:`
marker in the `.radapter_plugin` section): its name, its category — the plugin
type —, the machine architecture it was built for, and the SDK minor version it
was built for. The category is `gui` for a GUI plugin, `sql` for SQL backends
(`radapter_pq`), and `radapter` for the generic worker plugins
(`radapter_ros`, `radapter_test_plugin`, custom ones). The minor version and the
architecture are the ABI contract — the rest of the radapter build configuration
does not affect plugin compatibility; a plugin built for another architecture or
ABI minor is skipped by `find_plugin` and rejected by `load_plugin`.

The block is read straight from the plugin file without loading it, so a plugin
can be inspected (`plugin_meta(path)` -> `{name, category, arch, minor_version}`), and
found by type and/or name (`find_plugin(type [, name])`, skipping plugins built
for a different ABI minor version; plugins compiled into the executable are
considered first, then the plugin files in the search directories). `--gui`
tries every plugin of type `gui` in turn until one loads and exports the driver
(first-fitting: a broken or dependency-less `radapter_qt6` falls through to
`radapter_qt5`); `--gui-plugin <name>` implies `--gui` and restricts the choice
to that plugin name. `load_plugin("name")` matches a
compiled-in plugin by its metadata name, then scans the plugin files in the
search directories for that metadata name, then tries the file name
`lib<name>.so`. `load_plugin` checks the metadata before opening the library
and rejects a mismatch with the runtime's minor version.

### Plugins compiled into the executable

The stock plugins are compiled into the executable: the default
`RADAPTER_STATIC_PLUGINS` is `pq;test` in a shared-SDK build (the Qt GUI plugin
stays a runtime plugin there, so the Qt6/Qt5 choice happens at startup), and
`pq;gui;test` in a static build (`pq` when `RADAPTER_PQ=ON`, `gui` when the GUI
build is on — the one Qt plugin the build picked, `qt6` by preference; `ros` is
a distribution of its own and is never compiled in by default). Each one
registers itself at startup from a
static initializer (the `RADAPTER_PLUGIN` macro emits a
`StaticPluginRegistration` under `RADAPTER_STATIC_PLUGIN`), and `load_plugin`
calls its entry point directly. The SDK stays shared, so runtime plugins still
load beside them — the compiled-in registry is consulted first. `find_plugin`
returns the plugin's metadata name instead of a file path and `plugin_meta(name)`
reads the in-memory metadata:

```lua
local pq = find_plugin("sql", "radapter_pq")
load_plugin(pq)
```

`--gui` finds a compiled-in `gui` plugin by its type (its driver symbol is
registered through `RegisterStaticPluginSymbol`). With `RADAPTER_STATIC=ON`
(without `RADAPTER_MUSL`) there is no runtime loading at all, and only the
plugins listed in `RADAPTER_STATIC_PLUGINS` can be loaded by such a binary.

For a headless Debian deployment, build with `RADAPTER_GUI=OFF` and
`RADAPTER_STATIC=OFF` (or `RADAPTER_STATIC=ON` with the plugins compiled in, see
above; the `RADAPTER_MUSL=ON` build loads its glibc plugins through solo, see
[Fully static musl build](#fully-static-musl-build)). Install
application plugins under `/usr/lib/radapter/plugins`. Their dependencies,
including `libradapter-sdk.so`, must still be discoverable by the OS dynamic
linker; plugin lookup does not configure dependency search paths.

Invoke an installed script by absolute path from any working directory, e.g.
`/usr/bin/radapter /usr/share/gaz_cart/cart.lua`. Sibling Lua modules are resolved
relative to that script by `EvalFile`; native short names use the paths above.

## LuaJIT

```bash
sudo apt install libluajit2-5.1-dev
cmake -B build -G Ninja -DRADAPTER_JIT=ON
cmake --build build -j $(nproc)
```

JIT mode targets Lua 5.1. Embedded scripts ship as source rather than bytecode.

## Fully static musl build

Clang only, Linux. musl 1.2.6 (built from source, patched to the glibc ABI
solo needs: the TCB/compat layout and, on aarch64, a 48-byte
`pthread_mutex_t`) and LuaJIT; C++ comes from the Alpine Linux musl build of
libstdc++/libgcc. No libc++; the result is a fully static executable (`ldd`
reports "not a dynamic executable").

```bash
scripts/alpine-sysroot.sh amd64 out/alpine-sysroot/amd64
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DRADAPTER_STATIC=ON \
    -DRADAPTER_JIT=ON -DRADAPTER_JIT_STATIC=ON \
    -DRADAPTER_MUSL=ON \
    -DRADAPTER_ALPINE_SYSROOT=$PWD/out/alpine-sysroot/amd64 \
    -DRADAPTER_PREFER_SYSTEM_LIBS=OFF \
    -DRADAPTER_SQL_PLUGINS=sqlite \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build -j $(nproc)
```

`RADAPTER_MUSL` implies `RADAPTER_STATIC`, requires
`RADAPTER_ALPINE_SYSROOT` (an Alpine rootfs with `musl-dev libstdc++-dev gcc`,
created by `scripts/alpine-sysroot.sh`), `RADAPTER_PREFER_SYSTEM_LIBS=OFF` and
`RADAPTER_JIT` (the plugin images are built against LuaJIT), and
rejects the libpq and ROS 2 plugins, and compiles no plugins of its own: every plugin
is built separately against a glibc SDK (a second build directory with
`RADAPTER_SDK_ONLY=ON`; `scripts/Dockerfile.gui`/`.libpq`/`.ros` do exactly that) and
loaded at runtime through the [solo](https://github.com/cyanidle/solo) ELF loader
(`dlopen`/`dlsym` on the static executable). The executable registers its SDK symbols
with solo as the provider behind `libradapter-sdk.so` (`src/plugin/plugin_provider.cpp`):
`cmake/musl_sdk_sections.ld` links the libraries the public headers expose —
`radapter-sdk`, `fmt`, `rpcxx` (future and json), libuv and LuaJIT — into their own
`.radapter_sdk.*` sections (no symbol lists; the musl links use lld for its
archive-member pattern matching). A first link of the executable keeps those sections
next to a full symbol table, `cmake/sdk_exports.py` turns the symbols found in them into
a version script, and the final link exports exactly those names. That link is a
**static-pie** one — the executable stays fully static (no interpreter, no shared
libraries), but only a position-independent executable carries a dynamic section, and
its `.dynsym` is the SDK API the provider registers. Being an allocated section, it
survives `strip`, so the binary may be stripped like any other. Everything else the core
is linked with stays private to it: libc is served by solo's musl and glibc providers,
and the host libstdc++ answers for the C++ runtime of a glibc plugin (the weak C++
instantiations that live in the SDK libraries themselves are exported with them, which
is harmless: same ABI, same code). Qt is glibc/libstdc++ and is never linked into the
core. A local musl tarball can be passed
as `-DRADAPTER_MUSL_TARBALL=/path/to/musl-1.2.6.tar.gz`.
`-DRADAPTER_MIMALLOC=ON` swaps the allocator for mimalloc.

To exercise plugin loading in the musl build's `ctest`, point it at a test plugin from
the glibc SDK build: `-DRADAPTER_TEST_PLUGIN=<sdk-build>/bin/libradapter_test_plugin.so`.

## Static builds

`scripts/packages.sh static-native [linux-x86_64] [linux-aarch64]` builds the static
executables into `out/<arch>/radapter` (`amd64`, `aarch64`; build trees under
`out/static-build/`) with mimalloc, unstripped; the plugins are built
separately against a glibc SDK (`scripts/Dockerfile.gui` for the Qt plugins,
`scripts/Dockerfile.libpq`):

| Target | Output | Toolchain |
|---|---|---|
| `linux-x86_64` | `out/amd64/radapter` | host clang, musl + Alpine static libstdc++, static-pie |
| `linux-aarch64` | `out/aarch64/radapter` | `cmake/toolchain/musl_aarch64.cmake`: host clang cross-compiles for aarch64-linux-musl |

Cross builds use the host-built tools (`radapter-embed`) from a separate host
build dir (`$HOST_BUILD`, default `out/static-build/host`), configured and built
on demand. All arm64 builds are true cross-compiles on amd64 — no emulation.

Host tooling needed: `clang`/`clang++` (`CLANG`/`CLANGXX` override), `lld`, `python3`
(the solo symbol tables and the SDK export list are generated with it); for
aarch64 `linux-libc-dev-arm64-cross` (target kernel UAPI headers; or point
`RADAPTER_MUSL_UAPI_DIR` at them) and an aarch64 Alpine sysroot
(`scripts/alpine-sysroot.sh arm64 <dir>`, `EXTRA_CMAKE_ARGS="-DRADAPTER_ALPINE_SYSROOT=<dir>"`).

## Examples

See `examples/` — runnable demonstrations (most need live hardware/services):

| Script | What to see |
|---|---|
| `examples/websocket.lua` | Server ↔ client with msgpack + zlib compression |
| `examples/redis.lua` | RedisCache + RedisStream + `:await()` |
| `examples/sql.lua` | SQLite insert/select with callbacks and `:await()` |
| `examples/modbus.lua` | Modbus TCP master (needs a device on :1502) |
| `examples/serial/serial.lua` | Serial + SLIP + msgpack (pass port as arg) |
| `examples/chat/` | Multi-client group chat: headless server + QML GUI client |
| `examples/demo/` | QML gauge + Redis + Serial + `make_service` request/response |
| `tests/async.lua` | `promise`/`spawn`/`promisify`/`:await()` patterns |
| `examples/gui.lua` | Inline QML string, bidirectional color binding |
| `examples/modbus_table.lua` | `import radapter`'s `ModbusTable` — configurable live register table |
| `examples/can.lua` / `examples/cyphal.lua` | CAN/Cyphal (see `examples/setup_vcan.sh` for a virtual interface) |

## Tests

Self-checking scripts under `tests/` that the binary runs and exits 0/1 on:

| Script | What it verifies |
|---|---|
| `tests/smoke.lua` | Primary smoke test — every hardware-free worker, live roundtrips, naming |
| `tests/basic.lua` | Pipeline primitives, `wrap`/`unwrap`, `get`/`set` path syntax |
| `tests/modbus_loopback.lua` | Deep ModbusSlave ↔ ModbusMaster loopback |
| `tests/tags.lua` | Tag system (run with `--tags`) |

## GUI testing (offscreen)

The `QML_Tester` worker (available with `--gui`) lets you script QML UI interactions,
capture screenshots, and record/replay sessions — all headless under
`QT_QPA_PLATFORM=offscreen`, no display needed:

```bash
QT_QPA_PLATFORM=offscreen build/bin/radapter --gui -e '
local qt = QML_Tester()
local view = QML { url = "projects/scada/configurator/Configurator.qml",
    properties = { pickable_types = {}, initial_schemas = {} } }
qt:wait(500)
qt:screenshot("/tmp/configurator.png")
shutdown()
'
```

### Finding and inspecting items

Assign `objectName` in QML, then locate and inspect from Lua:

```lua
local qt = QML_Tester()
qt:windows()                              -- list open QML window titles
qt:set_window(0)                          -- select window by index (or title substring)
qt:find("submitBtn")                      -- find item by objectName; returns boolean
qt:find_all("regRow")                     -- all matching items
qt:prop("submitBtn", "text")              -- read a QML property
qt:prop("enabled")                        -- read property of the current item (last :find result)
qt:set_prop("label", "text", "OK")        -- set a property
local cx, cy = qt:center("btn")           -- get center coordinates in window space
```

### Emulating input

```lua
qt:click(200, 150)                        -- left-click at window coordinates
qt:click(200, 150, "right")               -- right-click
qt:dblclick(200, 150)                    -- double-click
qt:click_item("submitBtn")                -- click the center of a found item
qt:move(300, 200)                         -- mouse move
qt:wheel(200, 150, 120)                   -- scroll wheel (delta)
qt:key_click("Return")                   -- press + release a key
qt:key_click("A", "ctrl")                -- with modifiers ("shift","ctrl","alt","meta")
qt:key_press("Shift")                    -- press without releasing
qt:key_release("Shift")                  -- release a held key
qt:type("hello world")                   -- type a string one character at a time
```

Key names are case-insensitive: `"return"`, `"Return"`, `"RETURN"` all work. Supported names:
`"Return"`, `"Enter"`, `"Tab"`, `"Backspace"`, `"Space"`, `"Escape"`,
`"Left"`/`"Right"`/`"Up"`/`"Down"`, `"Home"`, `"End"`, `"PageUp"`/`"PageDown"`,
`"Insert"`, `"Delete"`, `"F1"`–`"F35"`, `"A"`–`"Z"`, `"0"`–`"9"`, `"Shift"`,
`"Control"`/`"Ctrl"`, `"Alt"`, `"Meta"`. Raw Qt key codes (integers) are also accepted.

### Screenshots

```lua
qt:screenshot("/tmp/result.png")          -- save window contents to PNG; returns boolean
```

### Record and replay

Record real user interactions (mouse clicks, moves, key presses, wheel events) to a JSON
file, then replay them later — useful for regression testing:

```lua
-- Record a session (user interacts manually while the script waits)
qt:record_start()
after(30000, function()
    local json = qt:record_stop("/tmp/session.json")
    shutdown()
end)

-- Replay at original speed, or 2x faster
qt:replay("/tmp/session.json")
qt:replay("/tmp/session.json", 2.0)

-- Replay from an inline JSON string
qt:replay_data(json_string, 3.0)
```

Replay injects the same Qt events (`QMouseEvent`, `QKeyEvent`, `QWheelEvent`) through
`QCoreApplication::sendEvent()` with the original inter-event delays (divided by the
speed multiplier). The recording format is a JSON array of `{t, type, x, y, btn, key,
mods, text, delta}` objects.

### Waiting

```lua
qt:wait(500)                              -- block and process events for N ms
qt:process_events()                       -- single non-blocking pass through the event loop
```

### Window and tab state persistence

The SCADA configurator saves window geometry, maximized/fullscreen state, screen
assignment, and tab layout across sessions via QSettings. This is gated on the global
context property `persistUi` (default `true`). Golden tests set `persistUi = false` to
prevent QSettings I/O from interfering with `QML_Tester` event replay.

## Special thanks

- smokie-l for inspiration
- [MobDebug](https://github.com/pkulchenko/MobDebug) for the remote debugger
