# radapter

**NodeJS-style plumbing for industrial/embedded integration.**  
Wire together Modbus, WebSocket, Redis, SQL, Serial, CAN, and QML GUI using short Lua scripts — with schema validation, async/await, and hot-reload.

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
# headless build needs no Qt at all
sudo apt install cmake ninja-build build-essential libpq-dev

# for the GUI build (RADAPTER_GUI) also:
sudo apt install qt6-base-dev qt6-declarative-dev qt6-charts-dev \
    qml6-module-qtquick-controls

cmake -B build -G Ninja
cmake --build build -j $(nproc)

build/bin/radapter tests/smoke.lua   # smoke test (self-checking, no hardware needed)
```

Set `CPM_SOURCE_CACHE=$HOME/.cache/CPM` to cache dependencies across builds.

TLS is fetched and built in-tree as a slim AWS-LC when the system OpenSSL is not
found. `RADAPTER_PREFER_SYSTEM_LIBS` defaults to `ON`: an installed OpenSSL (needs
`libssl-dev`) and the other installed CPM dependencies are used when present, and a
missing library still falls back to the fetched copy. Pass
`-D RADAPTER_PREFER_SYSTEM_LIBS=OFF` to always build the dependencies from source.

GUI support is detected, not assumed: `RADAPTER_GUI` defaults to `AUTO`, and the plain
configure above builds with GUI when `qt6-base-dev` / `qt6-declarative-dev` are installed
and headless otherwise. Every configure reports the outcome, e.g.

```
-- radapter: RADAPTER_GUI=AUTO -> GUI build (Qt GUI components found: Gui Qml Quick Widgets)
-- radapter: RADAPTER_GUI=AUTO -> headless build (Qt GUI components found: Gui, missing: Qml Quick Widgets)
```

`-D RADAPTER_GUI=ON` requires the Qt GUI packages and fails the configure naming the
missing components; `-D RADAPTER_GUI=OFF` forces a headless build even when they are
present.

`scripts/static-packages.sh` builds the three fully static headless executables
(linux-x86_64, linux-aarch64, windows-x86_64) into `out/static/` — see
[Static builds](#static-builds).

SQL and CAN backends are builtin plugins linked statically into `radapter-sdk`. Configure
which ones to include with semicolon-separated lists:

- `-D RADAPTER_SQL_PLUGINS="sqlite;pq"` (default: all)
- `-D RADAPTER_CAN_PLUGINS="virtualcan;socketcan"` (default: all)

Excluded plugins are not compiled and their dependencies (sqlite3, libpq) are not
required. Runtime (`load_plugin`) plugins can register extra backends with
`radapter::RegisterSqlBackend` / `radapter::RegisterCanBackend`
(`include/radapter/sql.hpp`, `include/radapter/can.hpp`).

The `--gui`, `--gui-no-auto-quit`, `--gui-record`, and `--gui-replay` flags are accepted
by every build, but a headless one rejects them with an error saying so.

## Packaging (DEB)

Two DEB packages are produced from separate build configurations — `radapter-headless`
and `radapter-gui`. They conflict with each other: only one can be installed at a time.

`-D RADAPTER_JIT=ON` swaps the embedded runtime to the system LuaJIT and renames the
packages to `radapter-jit-headless` / `radapter-jit-gui`. Every variant owns
`/usr/bin/radapter` and the same SDK path, so all four conflict with and replace each
other and none provides another name: a LuaJIT engine and a PUC-Lua engine are not
interchangeable. The cart stack ships the `-jit-` pair.

```bash
# radapter-headless — no GUI dependencies (RADAPTER_GUI=OFF also pins the DEB name)
cmake -G Ninja -D CMAKE_BUILD_TYPE=Release -D RADAPTER_GUI=OFF \
    -D CMAKE_INSTALL_PREFIX=/usr -B build-headless
cmake --build build-headless -j $(nproc)
(cd build-headless && cpack -G DEB)

# radapter-gui — with QML/GUI support + QML module dependencies
cmake -G Ninja -D CMAKE_BUILD_TYPE=Release -D RADAPTER_GUI=ON \
    -D CMAKE_INSTALL_PREFIX=/usr -B build-gui
cmake --build build-gui -j $(nproc)
(cd build-gui && cpack -G DEB)
```

Both configure lines set `RADAPTER_GUI` explicitly on purpose: the default `AUTO` picks
the variant from whatever Qt is installed, and packaging must not.

The packages install to `/usr/bin/radapter`, `/usr/lib/`, and `/usr/include/radapter/`.
Runtime dependencies are declared explicitly in `cmake/Packaging.cmake` (shlibdeps is
off): the common set is `libc6`, `libstdc++6`, `libgcc-s1`, `libpq5` (the GUI variant
adds the Qt6 C++ libraries and the QML modules loaded dynamically at runtime). With
`RADAPTER_PREFER_SYSTEM_LIBS=ON` (the default) the matching system libraries
(`libssl3`, `libpcre2-8-0`, ...) are shared and must be installed on the target.

Built packages:
- `build-headless/radapter-headless_3.0_amd64.deb`
- `build-gui/radapter-gui_3.0_amd64.deb`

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

## Architecture

radapter is a C++/Qt6 engine with a public SDK (`include/radapter/`). Three ways to extend it:

- **Lua scripts** — the normal path. Wire built-in workers, write transform functions, build pipelines.
- **Native plugins** — compile a separate `.so` against `radapter-sdk` and load at runtime with `load_plugin("path/to/lib.so")`. See `plugins/test.cpp` for the reference pattern.
- **Direct embedding** — link `radapter-sdk` into your own C++ executable and construct `radapter::Instance`.

Config structs are plain C++ structs annotated with `RAD_DESCRIBE`/`RAD_MEMBER`. The engine derives validation, conversion, and `--schema` output from that reflection automatically.

### Native Plugin Lookup

`load_plugin("gaz_nav")` can load `libgaz_nav.so` without a hard-coded path.
Short names (no directory separators) are tried in this order:

1. `RADAPTER_PLUGIN_DIR` (a single directory, highest priority).
2. `RADAPTER_PLUGIN_DIRS` (`;`-separated list, in order).
3. The executable directory.
4. The executable's `plugins` subdirectory.
5. `/usr/lib/radapter/plugins`.
6. The bare file name, resolved by the dynamic loader's own search paths as a
   last resort.

The platform library prefix and suffix are added when the name has no extension;
`gaz_nav` and `libgaz_nav.so` both work on Linux. Local paths win over
system-wide ones. Absolute paths and relative paths containing directory
separators are used as-is, without the additional fallbacks. Extra Lua arguments
still go to the plugin's `Initialize` method, and loading the same plugin twice
in one instance is an error. Load failures include each attempted candidate and
its error.
`radapter --plugin-dirs` prints the search directories in lookup order and exits;
per-candidate resolution attempts are logged at debug level (category `plugin`).

For a headless Debian deployment, build with `RADAPTER_GUI=OFF` and
`RADAPTER_STATIC=OFF` (static SDK builds do not support runtime plugins unless
built with `RADAPTER_MUSL=ON` + `RADAPTER_PLUGINS_WITH_SOLO=ON`, see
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

Clang only, Linux, headless. musl 1.2.6, compiler-rt builtins, libc++/libc++abi/
libunwind (from LLVM sources) and LuaJIT are fetched and built from source; the
result is a fully static executable (`ldd` reports "not a dynamic executable").

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DRADAPTER_GUI=OFF -DRADAPTER_STATIC=ON \
    -DRADAPTER_JIT=ON -DRADAPTER_JIT_STATIC=ON \
    -DRADAPTER_MUSL=ON -DRADAPTER_STATIC_LIBCXX=ON \
    -DRADAPTER_PLUGINS_WITH_SOLO=ON \
    -DRADAPTER_PREFER_SYSTEM_LIBS=OFF \
    -DRADAPTER_SQL_PLUGINS=sqlite \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build -j $(nproc)
```

`RADAPTER_MUSL` implies `RADAPTER_STATIC_LIBCXX` and requires
`RADAPTER_PREFER_SYSTEM_LIBS=OFF` (plus no `pq` SQL backend and no ROS2 plugin).
A local musl tarball can be passed as `-DRADAPTER_MUSL_TARBALL=/path/to/musl-1.2.6.tar.gz`.

`RADAPTER_PLUGINS_WITH_SOLO` restores runtime plugins (otherwise `RADAPTER_STATIC`
disables them) by routing `dlopen`/`dlsym` through the [solo](https://github.com/pg83/solo)
ELF loader: the executable exports its own symbols to solo, and plugins are
`-nostdlib` DSOs resolving SDK symbols from it. The symbols are read from the
executable's static symbol table, so do not strip the binary when using plugins.

## Static builds

`scripts/static-packages.sh [linux-x86_64] [linux-aarch64] [windows-x86_64]`
builds the static headless executables into `out/static/` (build trees under
`out/static-build/`):

| Target | Output | Toolchain |
|---|---|---|
| `linux-x86_64` | `radapter-linux-x86_64` | host clang, musl + static libc++ |
| `linux-aarch64` | `radapter-linux-aarch64` | `scripts/cmake/toolchain_musl_aarch64.cmake`: host clang cross-compiles for aarch64-linux-musl |
| `windows-x86_64` | `radapter-windows-x86_64.exe` | `scripts/cmake/toolchain_mingw_x86_64.cmake`: LLVM-MinGW, statically linked C/C++ runtime |

Cross builds use the host-built tools (`radapter-embed`) from a separate host
build dir (`$HOST_BUILD`, default `out/static-build/host`), configured and built
on demand.

Host tooling needed: `clang`/`clang++` (`CLANG`/`CLANGXX` override), `lld`; for
aarch64 `linux-libc-dev-arm64-cross` (target kernel UAPI headers; or point
`RADAPTER_MUSL_UAPI_DIR` at them); for Windows the unpacked LLVM-MinGW release at
`LLVM_MINGW_ROOT` (default `/opt/llvm-mingw`). No gcc cross toolchain is needed —
the aarch64 target's compiler-rt builtins, crtbegin/crtend, libc++ and LuaJIT are
built from the fetched LLVM and LuaJIT sources.

The Windows executable imports only Windows system DLLs (UCRT, KERNEL32, ...);
the C/C++ runtime is linked statically.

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
