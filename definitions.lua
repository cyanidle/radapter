---@meta radapter

---Load a native plugin, forwarding extra arguments to its Initialize method.
---Short names are matched against the plugins compiled into the executable
---(`RADAPTER_STATIC_PLUGINS`, by metadata name), then the plugin files in the
---search directories whose metadata carries that name, then
---`RADAPTER_PLUGIN_DIR`, `RADAPTER_PLUGIN_DIRS`, the executable directory, its
---`plugins` subdirectory, and `/usr/lib/radapter/plugins` (by file name). The
---plugin's ABI minor version is checked before the library is opened.
---@param path string
function load_plugin(path, ...) end

---Find the first compatible plugin (matching ABI minor version) by plugin type
---(the metadata category: "gui" for the Qt GUI plugins radapter_qt5/radapter_qt6,
---"sql" for SQL backends,
---"radapter" for the generic worker plugins), optionally restricted to a plugin
---name. Plugins compiled into the executable are considered first, then the
---plugin files in the search directories (later file names first, so
---radapter_qt6 precedes radapter_qt5). Returns the plugin's metadata name
---(for a compiled-in plugin) or its file path, or nil; both are accepted by
---plugin_meta() and load_plugin().
---@param category string
---@param name string?
---@return string|nil
function find_plugin(category, name) end

---Read a plugin's metadata without loading it. `category` is the plugin type:
---"gui" (Qt GUI plugins radapter_qt5/radapter_qt6), "sql" (SQL backends) or "radapter" (generic worker
---plugins, most custom ones), `arch` the architecture it was built for. A
---compiled-in plugin is addressed by its metadata name, a runtime plugin by
---its file path.
---@param path string
---@return {name: string, category: string, arch: string, minor_version: integer}
function plugin_meta(path) end

---Config schema of registered workers (as printed by `--schema`). No args -> a
---map of every worker; one name -> that worker's schema (or nil); several names
----> a map of just those.
---@param ... string
---@return table
function schema(...) end

---@param table table
---@param key string
---@param sep string?
---@return any
function get(table, key, sep) end

---Materializes a view first, then assigns into the table it now holds.
---@param table table
---@param key string
---@param value any
---@param sep string?
---@return table
function set(table, key, value, sep) end

---Return a CLI argument: a named `key=value` one by its key, or a positional
---one by its 1-based index. Without a fallback a missing argument is an
---error; pass one explicitly (even `nil`) for an optional default.
---@param name string|integer
---@param ... any
---@return string
function get_arg(name, ...) end

---Fail on a named CLI argument missing from the given declaration table (its
---keys are the accepted names). An unknown key in `args` is almost always a
---typo, and the default the script silently falls back to is never what the
---operator meant.
---@param spec table
function check_args(spec) end

---Register a callback to be called during shutdown, before workers are destroyed.
---Multiple callbacks accumulate; each is called in registration order.
---@param handler fun()
function on_shutdown(handler) end

---@param timeout number?
function shutdown(timeout) end

---Gracefully shut the instance down and exit the process with `code`.
---Overrides the stock `os.exit`: the shutdown starts immediately and the exit code reaches
---the host. The current call chain is unwound, so code that `pcall`s it keeps running, but
---the process still exits. `close` is accepted for compatibility and ignored - teardown
---always closes everything it owns.
---@param code number|boolean? exit status: a number, `true` for 0, `false` for 1, `nil` for 0
---@param close boolean? accepted and ignored
function os.exit(code, close) end

---Hot-reload the current instance, exactly as the `-w`/`--watch-dir` file watcher does
---(re-runs any `--pre-script` and the main script). Deferred: the current call returns
---first. A no-op when run without a host that acts on it.
function reload() end

---@param key string
---@param sep string?
---@return fun(object: any): any
function wrap(key, sep) end

---@param key string
---@param sep string?
---@return fun(object: any): any
function unwrap(key, sep) end

---Keep only `key` in a message while preserving its path. Messages without
---the key are suppressed by `pipe`; an empty key disables filtering.
---@param key string
---@param sep string?
---@return fun(object: table): table?
function filter(key, sep) end

---Recursively overlay configuration tables without mutating either input.
---Map fields merge by key; lists replace defaults as a unit. This is useful for
---passing deployment-specific options to plugin workers.
---@param defaults table?
---@param overrides table?
---@return table
function merge(defaults, overrides) end

---@param table any[]
function call_all(table, ...) end

-- TODO: docs regarding Service API
---@param request Worker
---@param responce Worker
---@param timeout number?
---@return fun(req: any, timeout: number?): asyncThunk
function make_service(request, responce, timeout) end

-- Declarative config (the `declare` module, required as `require "declare"`).

---A reference to another entry in the `objects` map, resolved at build time.
---@class RadRef
---@field ref string

---A buildable object: a worker or shared device.
---`config` may contain RadRef values (e.g. a Modbus master's `device`); a
---nested `{ type, config }` table is built inline and never named.
---@class RadObjectEntry
---@field type string -- name of the global factory (e.g. "ModbusMaster", "TcpModbusDevice")
---@field config table?

---A connection between two objects. Optional transform: at most one of
---wrap/unwrap/on (a field key). With none, it is a direct pipe.
---@class RadPipe
---@field from string
---@field to string
---@field wrap string?
---@field unwrap string?
---@field on string?

---The declarative document: the objects to build and the pipes between them.
---Any other top-level key is preserved by a save/load round trip.
---@class RadConfig
---@field objects table<string, RadObjectEntry>
---@field pipes RadPipe[]?

---@class declare
local declare = {}

---@class DeclareCtl
---@field stop fun(): promise<any> -- cancels the pipes, shuts the workers down; resolves when they are gone, so the same names can be built again

---Validate a config without building it: unknown factory types, dangling or
---cyclic references, malformed pipes. Returns the problems found, empty when
---the config is buildable.
---@param config RadConfig
---@return string[]
function declare.check(config) end

---Instantiate every object of a config and wire its pipes. Objects are built
---in sorted-name order, a `{ ref = "name" }` value resolves to the built
---object it names; `only` restricts the build to the named objects and their
---dependencies, dropping the pipes whose other end was not built. Returns the
---name-to-worker map and a control handle whose `stop()` shuts the workers
---down (inline objects included) in reverse build order.
---@param config RadConfig
---@param opts { only?: string[]|table<string, boolean>, pipes?: boolean }?
---@return table<string, any> built
---@return DeclareCtl ctl
function declare.build(config, opts) end

---Read a config document from a JSON file (`path`) or from a Redis hash
---(`key` with `host`/`port`/`db`): one hash field per object, `@name` fields
---for the other top-level keys.
---@param params { path?: string, key?: string, host?: string, port?: integer, db?: integer }
---@return RadConfig
function declare.load(params) end

---Write a config document to a JSON file (`path`) and/or a Redis hash (`key`
---with `host`/`port`/`db`).
---@param params { path?: string, key?: string, host?: string, port?: integer, db?: integer, config: RadConfig }
function declare.save(params) end


---@enum (key) loggingLevel
loggingLevel = {
    debug = 1,
    info = 2,
    warn = 3,
    error = 4,
}


---@class lfsAttrs
---@field dev string
---@field ino number 
---@field mode "file" | "directory" | "link" | "socket" | "named pipe" | "char device" | "block device" | "other"
---@field nlink any --number of hard links to the file
---@field uid any --user-id of owner (Unix only, always 0 on Windows)
---@field gid any --group-id of owner (Unix only, always 0 on Windows)
---@field rdev any --on Unix systems, represents the device type, for special file inodes. On Windows systems represents the same as dev
---@field access any --time of last access
---@field modification any --time of last data modification
---@field change any --time of last file status change
---@field size any --file size, in bytes
---@field permissions any --file permissions string
---@field blocks any --block allocated for file; (Unix only)
---@field blksize any --optimal file system I/O blocksize; (Unix only)

---@class lfs
lfs = {}

---@param filepath string
---@param request_name string?
---@return lfsAttrs, string?, number?
function lfs.attributes(filepath, request_name) end

---@param filepath string
---@param result_table table
---@return nil
function lfs.attributes(filepath, result_table) end

---@param path string
function lfs.chdir(path) end
    
---@param path string
function lfs.dir(path) end


--Creates a lockfile (called lockfile.lfs) in path if it does not exist and returns the lock. If the lock already exists checks if it's stale, using the second parameter (default for the second parameter is INT_MAX, which in practice means the lock will never be stale. To free the the lock call lock:free().
--In case of any errors it returns nil and the error message. In particular, if the lock exists and is not stale it returns the "File exists" message.
---@param path string
---@param seconds_stale number?
function lfs.lock_dir(path, seconds_stale) end

--Returns a string with the current working directory or nil plus an error string.
---@return string
function lfs.currentdir () end

--Lua iterator over the entries of a given directory. Each time the iterator is called with dir_obj it returns a directory entry's name as a string, or nil if there are no more entries. You can also iterate by calling dir_obj:next(), and explicitly close the directory before the iteration finished with dir_obj:close(). Raises an error if path is not a directory. 
---@param path string
---@return any, any
function lfs.dir (path) end -- -> iter, dir_obj


--Locks a file or a part of it. This function works on open files; the file handle should be specified as the first argument. The string mode could be either r (for a read/shared lock) or w (for a write/exclusive lock). The optional arguments start and length can be used to specify a starting point and its length; both should be numbers.
--Returns true if the operation was successful; in case of error, it returns nil plus an error string. 
---@param filehandle string
---@param mode any?
---@param start any?
---@param length any?
function lfs.lock (filehandle, mode, start, length) end

--Creates a link. The first argument is the object to link to and the second is the name of the link. If the optional third argument is true, the link will by a symbolic link (by default, a hard link is created). 
function lfs.link (old, new, symlink) end

--Creates a new directory. The argument is the name of the new directory.
--Returns true in case of success or nil, an error message and a system-dependent error code in case of error. 
function lfs.mkdir (dirname) end

--Removes an existing directory. The argument is the name of the directory.
--Returns true in case of success or nil, an error message and a system-dependent error code in case of error. 
---@param dirname string
---@return true, string?, number?
function lfs.rmdir (dirname) end

--Sets the writing mode for a file. The mode string can be either "binary" or "text". 
-- Returns true followed the previous mode string for the file, or nil followed by an error string in case of errors. 
-- On non-Windows platforms, where the two modes are identical, setting the mode has no effect, and the mode is always returned as binary. 
---@param file string
---@param mode "binary" | "text"
function lfs.setmode (file, mode) end

--Identical to attributes except that it obtains information about the link itself (not the file it refers to). It also adds a target field, containing the file name that the symlink points to. 
--On Windows this function does not yet support links, and is identical to attributes. 
function lfs.symlinkattributes (filepath, request_name) end

--Set access and modification times of a file. This function is a bind to utime function. The first argument is the filename, the second argument (atime) is the access time, and the third argument (mtime) is the modification time. Both times are provided in seconds (which should be generated with Lua standard function os.time). If the modification time is omitted, the access time provided is used; if both times are omitted, the current time is used.
--Returns true in case of success or nil, an error message and a system-dependent error code in case of error. 
function lfs.touch (filepath, atime, mtime) end

--Unlocks a file or a part of it. This function works on open files; the file handle should be specified as the first argument. 
--The optional arguments start and length can be used to specify a starting point and its length; both should be numbers.
-- Returns true if the operation was successful; in case of error, it returns nil plus an error string. 
function lfs.unlock (filehandle, start, length) end



---@class loggingMsg
---@field level loggingLevel
---@field msg string
---@field category string
---@field timestamp number

---@param fmt string
---@return string
function fmt(fmt, ...) end

---@class JsonEncodeOpts
---@field pretty boolean? -- human-readable indented output; default is compact

---@param data any
---@param opts JsonEncodeOpts?
---@return string
function json_encode(data, opts) end

---@param json string
---@return any
function json_decode(json) end

---An immutable binary buffer (C++ radapter::Bytes). This is how workers deliver binary
---payloads to Lua (process stdout, serial reads, websocket binary frames, msgpack
---binary fields). Reading: `b[i]`/`b:byte(i)` return the byte value at a 1-based
---index (negative counts from the end, nil out of range), `#b` is the size.
---`tostring(b)`/`fmt`/`log` render a hex dump (`bytes[3]: 01 02 ff`). Comparable
---with `==`; `..` concatenates with Bytes or a string into new Bytes. Writing is
---an error. Sent back to a worker, it stays binary (never UTF-8 reinterpreted).
---@class Bytes
local Bytes = {}

---Raw content as a Lua string.
---@return string
function Bytes.str(self) end

---Hex-encoded content (lowercase, no separators).
---@return string
function Bytes.hex(self) end

---@return integer
function Bytes.size(self) end

---Byte value at a 1-based index (default 1, negative counts from the end).
---@param i integer?
---@return integer?
function Bytes.byte(self, i) end

---Sub-range as new Bytes, string.sub() semantics.
---@param i integer?
---@param j integer?
---@return Bytes
function Bytes.sub(self, i, j) end

---Construct immutable Bytes from a string (raw copy), an array of integers
---(0-255), another Bytes (copy), or nothing (empty).
---@param from string|integer[]|Bytes|nil
---@return Bytes
function bytes(from) end

---Return a process-unique, monotonically increasing integer id.
---@return integer
function next_id() end

---@class promise<T>
---Subscribe to the settlement: the callback receives (result, err) exactly once.
---@overload fun(self: promise<T>, callback: fun(result: T?, err: string?))
promise = {
    ---Suspend the current fiber until the promise settles; returns (result, err).
    ---Works anywhere - every Lua entry point runs on a fiber.
    ---@generic T
    ---@param self promise<T>
    ---@return T?, string?
    await = function(self) end,
}

---@alias asyncThunk<TIn, TOut> fun(input: TIn): promise<TOut>

---Create a promise around callback-style async: `executor(done)` runs
---immediately; the first `done(result, err)` settles the promise. A rejected
---promise with no subscriber is reported as an error one event loop turn later.
---@generic T
---@param executor fun(done: fun(result: T?, err: string?))
---@return promise<T>
function promise(executor) end

---Run `fn` detached from the current fiber (concurrent execution); returns a
---promise settling with the result of the call, or (nil, traceback) if fn
---raises. Plain calls already suspend only the calling chain - spawn only
---to gain parallelism.
---@generic T
---@param fn fun(...): T?
---@return promise<T?>
function spawn(fn, ...) end

---Await a list of promises concurrently: resolves with a list of all results
---in the same order, or rejects with the first error.
---@generic T
---@param promises promise<T>[]
---@return promise<T[]>
function gather(promises) end

--- Wait for a message matching a filter from a pipe-able source.
--- Returns a promise that resolves with the first matching message and
--- automatically unsubscribes from the source when the filter matches.
---@generic T
---@param source table|userdata pipe-able source (has get_listeners)
---@param filter fun(msg: T): boolean
---@return promise<T>
function match_msg(source, filter) end

---Adapt a trailing-callback function: the returned wrapper produces a promise
---settling with whatever the callback receives as (result, err).
---@param fn fun(...) wrapped function whose last arg is a callback(result, err)
---@return fun(...): promise<any>
function promisify(fn) end

---Suspend the current fiber for `ms` milliseconds without blocking the event loop.
---Raises on a non-number or negative period, and unwinds the caller the same way
---`os.exit` does when an instance shutdown interrupts the sleep.
---@param ms number
function sleep(ms) end

---Attach a timeout to an awaitable: resolves with the awaitable's result, or
---rejects with "timeout of <ms>" when it does not settle within `timeout`
---milliseconds. Raises on a non-awaitable or a non-number/negative timeout.
---@generic T
---@param timeout number
---@param awaitable promise<T>
---@return promise<T>
function with_timeout(timeout, awaitable) end

---@class logging
---@overload fun(msg: string)
---@overload fun(fmt: string, ...)
log = {
    ---@param fmt string
    info = function (fmt, ...) end,
    ---@param fmt string
    warn = function (fmt, ...) end,
    ---@param fmt string
    error = function (fmt, ...) end,
    ---@param fmt string
    debug = function (fmt, ...) end,

    ---@param handler fun(msg: loggingMsg)?
    set_handler = function (handler) end,

    ---@param level loggingLevel
    ---@overload fun(category: string, level: loggingLevel)
    set_level = function (level) end,
}

---@generic T
---@alias MsgHandler fun(msg: T, source: Worker<any, T>): any
---@generic T
---@alias MsgHandlerEx fun(self: Worker<T, any>, msg: T, source: Worker<any, T>): any

---@generic T
---@class Events<T>
---@field get_listeners fun(self: Pipable<any, T>): MsgHandler<T>[]

---`Pipable<In, Out>` documents the direction of a message endpoint. `In` is
---what calling/sending to it accepts; `Out` is what it emits to `pipe()`.
---@generic TIn, TOut
---@class Pipable<TIn, TOut>: Events<TOut>
---@field call MsgHandlerEx<TIn>


---@generic TIn, TOut
---@class Worker<TIn, TOut>: Pipable<TIn, TOut>
---@overload fun(msg: TIn, source: Worker<any, TIn>)
---@field events Events
---@field name string auto-generated or explicitly configured unique worker name
---@field origin string Lua "file:line" where the worker was created, or "<CPP>"
---@field destroy fun(self: Worker) synchronously stop and delete the worker
---@field shutdown fun(self: Worker): promise<nil> asynchronously stop the worker; await it to know when it has finished

---@generic T
---@alias pipeInput Events<T>|MsgHandler<T>

---@generic T
---@param first pipeInput<T>
---@vararg pipeInput<T>
---@return fun() cancel -- removes all subscriptions created by this pipe() call
function pipe(first, ...) end

---@generic T
---@param source pipeInput<T>
---@param part string
---@param handler pipeInput<T>
---@return fun() cancel -- removes the subscription created by this on() call
function on(source, part, handler) end

---Linked pair of anonymous workers bridging the `key` namespace (neither is
---registered in `workers`). Calling `up` with `{key = X}` emits `X` from
---`down`; calling `down` with `X` emits `{key = X}` from `up`. Each side
---notifies the other's listeners, so piping `up` both from and to a transport
---does not echo.
---@param key string
---@param sep string? path separator (see get/set)
---@generic T
---@return Pipable<{[string]: T}, T> up # transport-facing side (wrapped messages)
---@return Pipable<T, {[string]: T}> down # child-facing side (unwrapped messages)
function pair(key, sep) end

---Lua-side analog of the QML model's branch(): returns a worker exchanging
---*unwrapped* messages with `parent` under the `key` namespace. The result is
---itself a valid parent for nested branch() calls.
---@generic TIn, TOut
---@param parent Pipable<TIn, TOut>
---@param key string
---@param sep string? path separator (see get/set)
---@return Pipable<any, any>
function branch(parent, key, sep) end

---@param worker Worker
---@param msg any
---@param sender Worker?
function notify_all(worker, msg, sender) end

---@param on_msg MsgHandlerEx
---@return Pipable
function create_worker(on_msg) end

---Look up a live worker by its unique name; nil if none exists.
---@type table<string, Worker?>
workers = {}

---@type table<integer|string, string>
---CLI arguments as the engine hands them over: positional tokens occupy the
---array part in order (`args[1]`, `args[2]`, ...); a `key=value` token
---arrives as `args.key` (the key is taken literally — `serial-port=x` sets
---`args["serial-port"]`). Read through get_arg(); document the accepted
---interface in the script's top-of-file comment and gate typo'd keys with
---check_args().
args = {}

---Absolute canonical path (realpath) of the currently executing script file.
---Set when a script is run via EvalFile and retargeted for the duration of
---every require(), so modules see their own path. Nil for inline evals (`-e`).
---@type string?
SCRIPT_PATH = nil

---Absolute canonical path (realpath) of the directory containing the currently
---executing script (follows require(), like SCRIPT_PATH). Nil for inline
---evals (`-e`).
---@type string?
SCRIPT_DIR = nil

---True when this build has GUI support and `--gui` was passed
---(i.e. `QML` / `QML_Tester` are usable).
---@type boolean
RADAPTER_GUI = false

---@class builtinTimer
builtinTimer = {}
function builtinTimer:Stop() end

---@param timeout number
---@param callback fun(): any
---@return builtinTimer
function after(timeout, callback) end

---@param timeout number
---@param callback fun(): any
---@return builtinTimer
function each(timeout, callback) end

---@class TestWorker: Worker
---@field Call fun(self: TestWorker, callback: fun(a: number, b: number, c: number)): nil

---@return TestWorker
function TestWorker (params) end

---@class SqlConfig : WorkerConfig
---@field type string -- database backend: "QSQLITE"/"sqlite"/"sqlite3" (sqlite plugin) or "QPSQL"/"postgres"/"postgresql"/"pq" (pq plugin); external plugins may register more
---@field db string -- SQLite file path or ":memory:"; PostgreSQL database name, conninfo or postgres:// URI (a conninfo/URI carries its own user/pass/port; the fields below are ignored then). PostgreSQL connects synchronously when the worker is created (worker creation fails if the server is unreachable; add connect_timeout=... to the conninfo/URI to bound the wait). client_encoding is always UTF8
---@field user string? -- PostgreSQL user
---@field pass string? -- PostgreSQL password
---@field port integer? -- PostgreSQL port (default 5432)
---@field reconnect_timeout integer? -- ms before the first PostgreSQL reconnect attempt; each further failure doubles it up to 30 s and a successful connection resets it (default 1000; 0 retries back-to-back and can spin the event loop while the server refuses connections)

---SQL database connection, one connection per worker. SQLite queries run on a
---dedicated thread, PostgreSQL runs non-blocking on the event loop. Placeholders
---are `?` on both backends (`$1..$n` is accepted by PostgreSQL too; a bare `?`
---has no type for PostgreSQL, write `?::text` or a similar cast). Rows come back
---as a list of lists; NULL is nil, BLOB is bytes.
---
---PostgreSQL reconnects in the background after the connection is lost. Queries
---issued while reconnecting wait in a queue and run once the connection is back;
---the query in flight when the connection drops fails (its outcome is unknown).
---@class SqlWorker: Worker
SqlWorker = {}

---@alias SqlCallback fun(result: any[][], error: string)

---@param statement string
---@param callback SqlCallback
---@return nil
function SqlWorker:Exec(statement, callback) end

---@param statement string
---@param params table
---@param callback SqlCallback
---@return nil
function SqlWorker:Exec(statement, params, callback) end

---@param statement string
---@return promise<any[][]>
function SqlWorker:Exec(statement) end

---@param statement string
---@param params table
---@return promise<any[][]>
function SqlWorker:Exec(statement, params) end

---@return SqlWorker
---@param params SqlConfig
function Sql (params) end


---An RTU device also takes `port` (the serial device path), `baud`, `data_bits`,
---`parity`, `stop_bits` and `byte_order`.
---@class ModbusMasterDevice
---@field reconnect_timeout_ms integer? -- ms before the first reconnect attempt, doubled per further failure up to 30 s (default 1000)
---@field exclusive boolean? (default true) -- RTU only: refuse a port another process already holds open

---An RTU device also takes `port` (the serial device path), `baud`, `data_bits`,
---`parity`, `stop_bits` and `byte_order`.
---@class ModbusSlaveDevice
---@field reconnect_timeout_ms integer? -- ms before the first reconnect attempt, doubled per further failure up to 30 s (default 1000)
---@field exclusive boolean? (default true) -- RTU only: refuse a port another process already holds open

---@class WorkerBaseParams
---@field name string? explicit unique worker name (auto-generated if omitted)
---@field category string? log category override

---@class ModbusMasterParams: WorkerBaseParams
---@field device ModbusMasterDevice
---@field slave_id number
---@field poll_rate number? milliseconds between polls (default 500)
---@field response_time number? ms to wait for response (default 150)
---@field write_retries number? (default 3)
---@field registers ModbusRegistersMap

---@class ModbusSlaveParams: WorkerBaseParams
---@field device ModbusSlaveDevice
---@field slave_id number
---@field registers ModbusRegistersMap

---@class ModbusRegisterPacking
---@field byte ("big"|"little")? byte order inside each 16-bit register: "big" = high byte first on the wire (default)
---@field word ("big"|"little")? register order of a 32-bit value: "big" = most significant register first (default)

---@class ModbusRegister
---@field index number 0-based register index
---@field type ("uint16"|"uint32"|"float32")?
---@field mode ("r"|"rw"|"w")?
---@field packing ModbusRegisterPacking?

---@class ModbusRegistersMap
---@field holding table<string, ModbusRegister>?
---@field coils table<string, ModbusRegister>?
---@field di table<string, ModbusRegister>?
---@field input table<string, ModbusRegister>?

---@return Worker
---@param params ModbusMasterParams
function ModbusMaster(params) end

---@return Worker
---@param params ModbusSlaveParams
function ModbusSlave(params) end

---@return ModbusMasterDevice
function TcpModbusDevice(params) end
---@return ModbusMasterDevice
function RtuModbusDevice(params) end

---@return ModbusSlaveDevice
function TcpModbusServer(params) end
---@return ModbusSlaveDevice
function RtuModbusServer(params) end

---@class QMLWorker: Worker
---A JS function in a message sent from QML (`radapter.model.send`) arrives in Lua as a
---callable returning a promise: `local res, err = fn(x):await()`.
QMLWorker = {}

---Send an event to the window: it arrives on the model node's `event` signal
---and never enters the state tree.
---@param payload any
function QMLWorker:event(payload) end

---Drop the window model's state, re-apply the node's `defaults`, then apply
---`state` when given.
---@param state table?
function QMLWorker:reset(state) end

---@class QMLParams
---@field url string local path, or an http(s) URL to fetch the QML over the network
---(remote same-directory components need a `qmldir`). A relative url resolves against the
---Lua script that asked for it: the script file's directory, or the script's URL when it
---was loaded over HTTP — not the working directory.
---@field properties table<string, any>? global context properties of the view; a Lua
---function becomes a JS function returning a promise that resolves with the Lua result
---(and rejects when the call raises)

---@return QMLWorker
---@param params QMLParams
function QML(params) end;

---@return QMLWorker
---@param qmlSource string
function QML(qmlSource) end;

---A QML component compiled to a browser page and served over HttpServer (no GUI
---needed: it compiles with the engine's qmlcore). A relative `url`/`theme`
---resolves against the Lua script that constructed the worker.
---@class QmlPageConfig : WorkerBaseParams
---@field url string the .qml file compiled into the page (the component is named after it)
---@field title string? page `<title>` (default: the component name)
---@field hub integer? port of the json view hub the page connects to on its own host; 0 leaves it to the page
---@field view string? hub namespace the page consumes (default: the component name)
---@field views table<string, string>? `{ page_property = namespace }` extra hub namespaces
---@field theme string? stylesheet served as `/theme.css`

---@class QmlPage : Worker
QmlPage = {}

---A native handler mounting the page on an HttpServer route:
---`http:Route("/", page:CreateHttpHandler())`.
---@return table
function QmlPage:CreateHttpHandler() end

---@return QmlPage
---@param params QmlPageConfig
function QmlPage(params) end

-- QML UI test worker (available only with --gui).  Construct with no arguments.
---@class QML_Tester : Worker
QML_Tester = {}

---Process events for `ms` milliseconds, blocking.
---@param ms integer
function QML_Tester:wait(ms) end

---Process all pending events (single pass, non-blocking).
function QML_Tester:process_events() end

---Select the current window by index (0-based) or title substring.
---@param idx_or_title integer|string
function QML_Tester:set_window(idx_or_title) end

---Return a list of window titles (1-based Lua array).
---@return string[]
function QML_Tester:windows() end

---Find an item by objectName in the current window. Sets it as current item.
---@param objectName string
---@return boolean true if found
function QML_Tester:find(objectName) end

---Return the objectNames of all items matching `objectName` in the current window.
---@param objectName string
---@return string[]
function QML_Tester:find_all(objectName) end

---Read a property of the current item, or of a named item.
---@overload fun(self: QML_Tester, propName: string): any
---@overload fun(self: QML_Tester, itemName: string, propName: string): any
function QML_Tester:prop(itemName, propName) end

---Set a property on the current item, or on a named item.
---@overload fun(self: QML_Tester, propName: string, value: any)
---@overload fun(self: QML_Tester, itemName: string, propName: string, value: any)
function QML_Tester:set_prop(itemName, propName, value) end

---Return the center (x, y) of the current item in window coordinates.
---@overload fun(self: QML_Tester): number, number
---@overload fun(self: QML_Tester, itemName: string): number, number
function QML_Tester:center(itemName) end

---Left-click at window coordinates (x, y).  Optional button: "left" (default), "right", "middle".
---@param x number
---@param y number
---@param button? string
function QML_Tester:click(x, y, button) end

---Double-click at window coordinates (x, y).  NOTE: the injected
---MouseButtonDblClick is dropped by Qt's delivery agent, so this currently
---behaves as a single click — onDoubleClicked handlers will not fire.
---@param x number
---@param y number
---@param button? string
function QML_Tester:dblclick(x, y, button) end

---Mouse press (without release) at (x, y).
---@param x number
---@param y number
---@param button? string
function QML_Tester:press(x, y, button) end

---Mouse release at (x, y).
---@param x number
---@param y number
---@param button? string
function QML_Tester:release(x, y, button) end

---Move the mouse to (x, y).
---@param x number
---@param y number
function QML_Tester:move(x, y) end

---Scroll wheel at (x, y) by delta (positive = up).
---@param x number
---@param y number
---@param delta integer
function QML_Tester:wheel(x, y, delta) end

---Click the center of the current item, or of a named item.
---@param objectName? string
function QML_Tester:click_item(objectName) end

---Press and release a key.  Optional modifiers: "shift", "ctrl", "alt", "meta".
---Key names are case-insensitive ("return", "RETURN", "Return" all work).
---@param key string|integer key name (e.g. "Return", "Tab", "A") or Qt key code
---@param ... string optional modifier strings
function QML_Tester:key_click(key, ...) end

---Press a key (without release).
---@param key string|integer
---@param ... string
function QML_Tester:key_press(key, ...) end

---Release a held key.
---@param key string|integer
---@param ... string
function QML_Tester:key_release(key, ...) end

---Type a string of text, one character at a time (with 5ms gaps).
---@param text string
function QML_Tester:type(text) end

---Save a screenshot of the current window to `path` (PNG).
---@param path string
---@return boolean true on success
function QML_Tester:screenshot(path) end

---Start recording user input events on the current window.
function QML_Tester:record_start() end

---Stop recording and return the captured events as a table (array of event maps).
---Events have at least a `type` field: "note" for radapter.note markers (with `data`
---and `t`), or input events ("mousePress", "mouseRelease", "mouseMove", "keyPress",
---"keyRelease", "wheel") with coordinates/button/key fields and a `t` timestamp.
---@return table
function QML_Tester:record_stop() end

---Replay a recorded event log from a JSON file.
---@param path string
---@param speed? number replay speed multiplier (default 1.0)
function QML_Tester:replay(path, speed) end

---Replay events from an inline JSON string.
---@param json string
---@param speed? number
function QML_Tester:replay_data(json, speed) end

---Run the QML JavaScript garbage collector (drops unreachable JS objects now).
function QML_Tester:gc() end

---@return QML_Tester
function QML_Tester() end

---@class RedisCacheWorker: Worker
RedisCacheWorker = {}

---@alias RedisCallback fun(result: any, error: string)

---@param query string
---@return promise<any>
function RedisCacheWorker:Exec(query) end

---@param query string
---@param callback RedisCallback
---@return nil
function RedisCacheWorker:Exec(query, callback) end

---@param query string
---@param args any[]
---@return promise<any>
function RedisCacheWorker:Exec(query, args) end

---@param query string
---@param args any[]
---@param callback RedisCallback
---@return nil
function RedisCacheWorker:Exec(query, args, callback) end

---@class RedisConfig
---@field host string?
---@field port number?
---@field db number?
---@field reconnect_timeout number? -- ms before the first reconnect attempt, doubled per further failure up to 30 s (default 1000)

---@class RedisCacheConfig : RedisConfig
---@field hash_key string?
---@field enable_keyevents boolean?

---@return RedisCacheWorker
---@param params RedisCacheConfig
function RedisCache(params) end

---@class RedisStreamConfig : RedisConfig
---@field stream_key string
---TODO: other fields and enums

---@return Worker
---@param params RedisStreamConfig
function RedisStream(params) end

---@class WebsocketServerParams : WorkerConfig
---@field port integer -- TCP port to listen on
---@field host string? -- bind address (default "0.0.0.0")
---@field per_client boolean? -- route per connection ({id=msg}); else broadcast (default false)
---@field origin string? -- Origin header value (default "radapter")
---@field cert_file string? -- PEM certificate for wss://
---@field key_file string? -- PEM private key for wss://
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression
---@field protocol ("json"|"msgpack")? -- frame payload encoding (default "json")
---@field compression_level integer? -- zlib -1 / zstd 3 / lz4: 1..12 HC, <0 acceleration

---@class WebsocketClientParams : WorkerConfig
---@field url string -- websocket server URL (ws:// or wss://)
---@field reconnect_timeout integer? -- ms before the first reconnect attempt, doubled per further failure up to 30 s (default 10000)
---@field origin string? -- Origin header value (default "radapter")
---@field cert_file string? -- PEM certificate for wss://
---@field key_file string? -- PEM private key for wss://
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression
---@field protocol ("json"|"msgpack")? -- frame payload encoding (default "json")
---@field compression_level integer? -- zlib -1 / zstd 3 / lz4: 1..12 HC, <0 acceleration

---@return Worker
---@param params WebsocketServerParams
function WebsocketServer(params) end

---@return Worker
---@param params WebsocketClientParams
function WebsocketClient(params) end

---@class LocalServerConfig : WorkerConfig
---@field socket string -- local socket / named-pipe name to listen on
---@field protocol ("json"|"msgpack")? -- frame payload encoding (default "json")
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression
---@field per_client boolean? -- route per connection ({id=msg}); else broadcast (default false)

---@class LocalClientConfig : WorkerConfig
---@field socket string -- server socket name to connect to
---@field protocol ("json"|"msgpack")? -- frame payload encoding (default "json")
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression
---@field reconnect_timeout integer? -- ms before the first reconnect attempt, doubled per further failure up to 30 s (default 300)

---Per-client routed local-IPC server (QLocalServer). Inbound arrives as
---{ ["<clientId>"] = payload }; send { ["<clientId>"] = payload } to reply to one.
---Events: { connected = id } / { disconnected = id }.
---@param params LocalServerConfig
---@return Worker
function LocalServer(params) end

---Local-IPC client (QLocalSocket) that reconnects on drop. Inbound messages are
---written to the socket; received frames are emitted; state on the event channel.
---@param params LocalClientConfig
---@return Worker
function LocalClient(params) end

---@class TcpServerConfig : WorkerConfig
---@field host string? -- address to bind (default "0.0.0.0")
---@field port integer? -- TCP port to listen on; 0 picks an ephemeral one, see Port() (default 0)
---@field protocol ("json"|"msgpack")? -- frame payload encoding (default "json")
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression
---@field per_client boolean? -- route per connection ({id=msg}); else broadcast (default false)

---@class TcpClientConfig : WorkerConfig
---@field host string -- server host name or IP address
---@field port integer -- server TCP port
---@field protocol ("json"|"msgpack")? -- frame payload encoding (default "json")
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression
---@field reconnect_timeout integer? -- ms before the first reconnect attempt, doubled per further failure up to 30 s (default 300)

---Framed-length TCP server (libuv). With per_client inbound arrives as
---{ ["<clientId>"] = payload } and { ["<clientId>"] = payload } replies to one
---client; otherwise inbound is the raw payload and a send broadcasts to all.
---Events: { connected = id } / { disconnected = id }.
---@class TcpServerWorker : Worker
TcpServerWorker = {}

---@return integer -- the port actually bound (useful with port = 0)
function TcpServerWorker:Port() end

---@param params TcpServerConfig
---@return TcpServerWorker
function TcpServer(params) end

---TCP client that reconnects on drop, trying each resolved address of the host
---in turn. Inbound messages are framed and written; received frames are
---emitted; state on the event channel as { state = "ConnectedState" } etc.
---@param params TcpClientConfig
---@return Worker
function TcpClient(params) end

---@class UdpServerConfig : WorkerConfig
---@field host string? -- address to bind (default "0.0.0.0")
---@field port integer? -- UDP port to listen on; 0 picks an ephemeral one, see Port() (default 0)
---@field protocol ("json"|"msgpack")? -- one payload per datagram (default "json")
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression
---@field per_client boolean? -- route per peer ({ "ip:port" = msg }); else broadcast (default false)
---@field peer_timeout integer? -- ms of silence after which a peer is forgotten (0 = never, default 60000)

---@class UdpClientConfig : WorkerConfig
---@field host string -- server host name or IP address
---@field port integer -- server UDP port
---@field protocol ("json"|"msgpack")? -- one payload per datagram (default "json")
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression

---Datagram UDP server (libuv). Each peer is remembered by its "ip:port" id:
---events { connected = "ip:port" } on the first valid datagram from a new peer
---and { disconnected = "ip:port" } when it has been silent for peer_timeout.
---With per_client inbound arrives keyed by the peer id and a keyed map replies
---to those peers; otherwise inbound is the raw payload and a send goes to every
---known peer.
---@class UdpServerWorker : Worker
UdpServerWorker = {}

---@return integer -- the port actually bound (useful with port = 0)
function UdpServerWorker:Port() end

---@param params UdpServerConfig
---@return UdpServerWorker
function UdpServer(params) end

---The server is resolved once at construction; datagrams are sent to it and
---accepted from it only (the socket is connected to the server address).
---@param params UdpClientConfig
---@return Worker
function UdpClient(params) end

---@class MqttSubscription
---@field qos (0|1|2)? -- requested QoS (default 0)
---@field format ("json"|"text"|"bytes")? -- payload codec override for this filter
---@field handler fun(payload: any)? -- called per inbound message on this filter

---@class MqttPublishOptions
---@field qos (0|1|2)? -- publish QoS (default 0)
---@field retain boolean? -- publish the message as retained (default false)
---@field format ("json"|"text"|"bytes")? -- payload codec override for this topic

---@class MqttWill
---@field topic string
---@field payload string? -- raw will payload
---@field qos (0|1|2)? -- (default 0)
---@field retain boolean? -- (default false)

---@class MqttTls
---@field ca_file string -- trusted CA certificates (PEM)
---@field cert_file string? -- client certificate (PEM)
---@field key_file string? -- client private key (PEM)
---@field verify boolean? -- verify the broker certificate (default true)
---@field tls_version string? -- e.g. "tlsv1.2"
---@field ciphers string?

---@class MqttClientConfig : WorkerConfig
---@field url string -- broker URL: tcp:// or mqtt:// (port 1883), ssl:// or mqtts:// (port 8883)
---@field client_id string? -- default "radapter-<worker>-<random>"
---@field username string?
---@field password string?
---@field keep_alive integer? -- seconds between PINGREQ, 0 disables (default 60)
---@field clean_session boolean? -- (default true)
---@field version ("3.1.1"|"5")? -- MQTT protocol version (default "3.1.1")
---@field reconnect_timeout integer? -- ms before the first reconnect attempt, doubled per further failure up to 30 s (default 1000)
---@field format ("json"|"text"|"bytes")? -- payload codec (default "json")
---@field subs table<string, MqttSubscription>? -- topic filter -> subscription, resubscribed on every connect
---@field pubs table<string, MqttPublishOptions>? -- publish topic -> default options
---@field will MqttWill?
---@field tls MqttTls? -- required for ssl:// and mqtts://

---MQTT client (libmosquitto). Publish by sending { [topic] = payload }; each
---field is one publish. Subscribed messages arrive in the same shape (one field
---per message) and subscription handlers get just the payload. State events:
---{ state = "ConnectedState" | "UnconnectedState" }.
---@class MqttClientWorker : Worker
MqttClientWorker = {}

---@param topic string
---@param payload any
---@param opts MqttPublishOptions?
---@return promise<boolean>
function MqttClientWorker:Publish(topic, payload, opts) end

---@param topic string
---@param payload any
---@param opts MqttPublishOptions?
---@param callback fun(ok: boolean, err: string?)
---@return nil
function MqttClientWorker:Publish(topic, payload, opts, callback) end

---@param filter string
---@param qos (0|1|2)?
---@return promise<integer> -- QoS granted by the broker
function MqttClientWorker:Subscribe(filter, qos) end

---@param filter string
---@param qos (0|1|2)?
---@param callback fun(granted: integer, err: string?)
---@return nil
function MqttClientWorker:Subscribe(filter, qos, callback) end

---@param filter string
---@return promise<boolean>
function MqttClientWorker:Unsubscribe(filter) end

---@param filter string
---@param callback fun(ok: boolean, err: string?)
---@return nil
function MqttClientWorker:Unsubscribe(filter, callback) end

---@param params MqttClientConfig
---@return MqttClientWorker
function MqttClient(params) end

---@class MqttServerConfig : WorkerConfig
---@field port integer? -- TCP port to listen on (default 1883)
---@field host string? -- address to bind (default "0.0.0.0")
---@field users table<string, string>? -- username -> password; when set, clients must authenticate
---@field max_clients integer? -- refuse connections beyond this many clients (0 = unlimited, default 0)
---@field format ("json"|"text"|"bytes")? -- payload codec (default "json")
---@field pubs table<string, MqttPublishOptions>? -- publish topic -> default options

---MQTT broker (3.1.1 and 5, async_mqtt on the libuv socket). Publish to the
---connected clients by sending { [topic] = payload } or with Publish(); client
---publishes arrive in the same shape on the data channel. Events:
---{ connected = client_id } / { disconnected = client_id }.
---@class MqttServerWorker : Worker
MqttServerWorker = {}

---@param topic string
---@param payload any
---@param opts MqttPublishOptions?
---@return promise<boolean>
function MqttServerWorker:Publish(topic, payload, opts) end

---@param topic string
---@param payload any
---@param opts MqttPublishOptions?
---@param callback fun(ok: boolean, err: string?)
---@return nil
function MqttServerWorker:Publish(topic, payload, opts, callback) end

---@return string[] -- client ids currently connected
function MqttServerWorker:Clients() end

---@param params MqttServerConfig
---@return MqttServerWorker
function MqttServer(params) end

---Fields common to every worker config.
---@class WorkerConfig
---@field name string? -- explicit worker name (else one is generated)
---@field category string? -- log category override

---@class ProcessConfig : WorkerConfig
---@field program string -- executable to run
---@field arguments string[]? -- argv (no shell; passed literally)
---@field working_dir string? -- cwd for the child
---@field autostart boolean? -- start on construction (default true)
---@field merge_stderr boolean? -- fold stderr into the stdout data channel
---@field binary BinaryParams? -- if set, use BinaryWorker msgpack framing for stdout and stdin

---A child process. Without `binary`: stdout arrives as `{stdout = <string>}` on the
---data channel; `pipe(proc, fn)` receives each chunk. stderr and lifecycle land on
---`proc.events`: `{stderr}`, `{started}`, `{finished=true, exit_code}` on normal exit /
---`{finished=true, signal=true}` when killed, `{error}`. Inbound strings/Bytes are
---written to stdin.
---
---With `binary`: extends BinaryWorker — stdout and stdin use the configured framing
---and msgpack protocol; messages in both directions are arbitrary decoded objects.
---Destroying the worker terminates the child.
---@class ProcessWorker : Worker
ProcessWorker = {}

---Start the process if it is not already running.
function ProcessWorker:Start() end
---Write bytes to the child's stdin; returns the number of bytes written.
---@param data string|Bytes
---@return integer
function ProcessWorker:Write(data) end
---Request graceful termination (SIGTERM).
function ProcessWorker:Terminate() end
---Force-kill the child (SIGKILL).
function ProcessWorker:Kill() end
---Send a signal to the child process. Accepts a signal name ("INT", "SIGINT",
---"TERM", "HUP", "USR1", "USR2", "QUIT") or a signal number (2, 15, 1, ...).
---SIGTERM and SIGKILL delegate to Terminate/Kill; other signals are Unix-only.
---Raises if the process is not running or the signal name is unknown.
---@param signal string|integer
function ProcessWorker:Signal(signal) end
---Close the child's stdin (EOF).
function ProcessWorker:CloseStdin() end
---@return integer -- the child's PID (0 if not running)
function ProcessWorker:Pid() end
---@return "not_running"|"starting"|"running"
function ProcessWorker:State() end

---@param params ProcessConfig
---@return ProcessWorker
function Process(params) end

---@class HttpConfig : WorkerBaseParams
---@field base_url string? prepended to relative request URLs
---@field user_agent string? User-Agent header (default "radapter")
---@field follow_redirects boolean? follow 3xx redirects (default true)
---@field timeout_ms integer? abort a request after this many ms (default 30000; 0 = no timeout)
---@field response_format ("raw"|"json"|"text")? how to decode response bodies (default "text")
---@field cert_file string? PEM client certificate for mutual TLS
---@field key_file string? PEM private key for mutual TLS

---Per-request options; all fields override the worker config for that request.
---@class HttpRequestOpts
---@field headers table<string, string>? extra request headers
---@field query table<string, string>? query parameters appended to the URL
---@field format ("raw"|"json"|"text")? response body decoding for this request
---@field timeout_ms integer? request timeout override

---@class HttpResponse
---@field status integer HTTP status code
---@field headers table<string, string> response headers
---@field body any decoded body (string|table|userdata per response_format)

---@alias HttpCallback fun(response: HttpResponse, error: string)

---URLs are parsed strictly: spaces and non-ASCII characters must be
---percent-encoded; prefer opts.query for query parameters.
---@class HttpWorker : Worker
HttpWorker = {}

---@param url string
---@param opts HttpRequestOpts?
---@return promise<HttpResponse>
function HttpWorker:Get(url, opts) end
---@param url string
---@param callback HttpCallback
---@return nil
function HttpWorker:Get(url, callback) end
---@param url string
---@param opts HttpRequestOpts?
---@param callback HttpCallback
---@return nil
function HttpWorker:Get(url, opts, callback) end

---@param url string
---@param body any?
---@param opts HttpRequestOpts?
---@return promise<HttpResponse>
function HttpWorker:Post(url, body, opts) end
---@param url string
---@param body any?
---@param opts HttpRequestOpts?
---@param callback HttpCallback
---@return nil
function HttpWorker:Post(url, body, opts, callback) end

---@param url string
---@param body any?
---@param opts HttpRequestOpts?
---@return promise<HttpResponse>
function HttpWorker:Put(url, body, opts) end

---@param url string
---@param body any?
---@param opts HttpRequestOpts?
---@return promise<HttpResponse>
function HttpWorker:Patch(url, body, opts) end

---@param url string
---@param opts HttpRequestOpts?
---@return promise<HttpResponse>
function HttpWorker:Delete(url, opts) end

---@param url string
---@param opts HttpRequestOpts?
---@return promise<HttpResponse>
function HttpWorker:Head(url, opts) end

---@param url string
---@param opts HttpRequestOpts?
---@return promise<HttpResponse>
function HttpWorker:Options(url, opts) end

---@param params HttpConfig
---@return HttpWorker
function Http(params) end

---@class AppInfo
---@field executable string -- absolute path to the running radapter binary
---@field dir string -- directory containing the binary
---@field name string -- application name
---@field pid integer -- this process's PID
---@field qt_version string -- runtime Qt version (e.g. "6.5.3")

---Info about the running process, via Qt's QCoreApplication.
---@return AppInfo
function app_info() end

---@class BinaryParams
---@field framing "slip"|"line"
---@field protocol "msgpack"|"text"
---@field crc "modbus"?
---@field compression ("zlib"|"zstd"|"lz4")? -- optional payload compression (slip framing only)
---@field compression_level integer? -- zlib -1 / zstd 3 / lz4: 1..12 HC, <0 acceleration

---@class SerialParams : BinaryParams
---@field port string
---@field baud number
---@field data_bits integer? 5..8 (default 8)
---@field parity "no"|"even"|"odd"|"space"|"mark"? (default "no")
---@field stop_bits "1"|"1.5"|"2"? (default "1")
---@field flow_control "no"|"hardware"|"software"? (default "no")
---@field open_mode "read"|"r"|"write"|"w"|"read_write"|"rw"? (default "read_write")
---@field exclusive boolean? (default true) -- refuse a port another process already holds open


---@class SerialWorker : Worker

---@return SerialWorker
---@param params SerialParams
function Serial(params) end

---Reads/writes msgpack-framed messages over stdin/stdout (not stderr).
---The worker name is always "radapter.stdio".
---Its `.events` channel emits `{ closed = true }` when stdin reaches EOF (e.g. a parent
---process exited), so a child can self-terminate when its launcher goes away.
---@class StdioWorker : Worker

---@return StdioWorker
---@param params BinaryParams
function STDIO(params) end



---@class CanFilter
---@field match ("both" | "normal" | "extended")?
---@field type ("data" | "request" | "error")?
---@field id number
---@field mask number

---CAN backend key: `"socketcan"` (Linux AF_CAN interface such as `can0` or `vcan0`),
---`"slcan"` (LAWICEL SLCAN adapter on a serial port such as `/dev/ttyUSB0`, classic CAN
---only; load the `serialcan-weact` plugin for WeAct CAN FD) or `"virtualcan"` (in-process
---bus named by `device`, for tests and local wiring); all are builtin plugins, external
---plugins may register more.
---`can_fd` (default false) enables CAN FD on the device and is required in addition to
---the per-frame `can_fd`/`bitrate_switch`. `bitrate` is handled by the backend where
---supported (socketcan expects the interface to be configured already; slcan sends the
---SLCAN bitrate code at open; virtualcan ignores it); `data_bitrate` is accepted for
---compatibility and not applied.
---@class CanParams
---@field plugin string
---@field device string
---@field filters CanFilter[]?
---@field bitrate number?
---@field can_fd boolean?
---@field data_bitrate number?


---A CAN frame. `frame_id` is a number, or a string parsed as base-16. `payload`
---takes a string, [Bytes], a single byte value (0-255) or an array of byte values
---(an empty array/map is an empty payload); anything else raises.
---`bitrate_switch` is the CAN FD bit-rate switch: a frame with the switch set is an FD
---frame, so the device has to be opened with `can_fd = true`; FD frames without it
---transmit their data phase at the nominal bit rate. On send only `data` and `request`
---frame types are writable; on receive `frame_type` may also be `unknown` or `invalid`.
---@class CanFrame
---@field frame_id string | number
---@field payload string | number | Bytes | integer[]?
---@field extended_id boolean?
---@field can_fd boolean?
---@field bitrate_switch boolean?
---@field frame_type ("data" | "request" | "error" | "unknown" | "invalid")?

---`can.events` emits `{state = "<state>"}`, `{written = <n>}` (`n` frames acknowledged in
---one batch), `{error = "<message>"}` on failures, and `{flushed = true}` once everything
---written since the previous `flushed` was acknowledged, failed, or dropped by a
---disconnect (a device that acknowledges synchronously emits it for every frame). `flushed`
---is edge-triggered, so subscribe before writing: await the end of a burst with
---`match_msg(can.events, function(msg) return msg.flushed or msg.error end)`.
---@class CanWorker : Worker<CanFrame, CanFrame>
---@overload fun(frame: CanFrame, source: Worker)

---@return CanWorker
---@param params CanParams
function CAN(params) end

---@alias CyphalType
---| "uavcan.node.ExecuteCommand.Request.1.0"
---| "uavcan.node.ExecuteCommand.Request.1.1"
---| "uavcan.node.ExecuteCommand.Request.1.2"
---| "uavcan.node.ExecuteCommand.Response.1.0"
---| "uavcan.node.ExecuteCommand.Response.1.1"
---| "uavcan.node.ExecuteCommand.Response.1.2"
---| "uavcan.node.GetInfo.Request.1.0"
---| "uavcan.node.GetInfo.Response.1.0"
---| "uavcan.node.GetTransportStatistics.Request.0.1"
---| "uavcan.node.GetTransportStatistics.Response.0.1"
---| "uavcan.node.Health.1.0"
---| "uavcan.node.Heartbeat.1.0"
---| "uavcan.node.ID.1.0"
---| "uavcan.node.IOStatistics.0.1"
---| "uavcan.node.Mode.1.0"
---| "uavcan.node.Version.1.0"
---| "uavcan.node.port.ID.1.0"
---| "uavcan.node.port.List.1.0"
---| "uavcan.node.port.ServiceID.1.0"
---| "uavcan.node.port.ServiceIDList.1.0"
---| "uavcan.node.port.SubjectID.1.0"
---| "uavcan.node.port.SubjectIDList.1.0"
---| "uavcan.primitive.Empty.1.0"
---| "uavcan.primitive.String.1.0"
---| "uavcan.primitive.Unstructured.1.0"
---| "uavcan.primitive.array.Bit.1.0"
---| "uavcan.primitive.array.Integer16.1.0"
---| "uavcan.primitive.array.Integer32.1.0"
---| "uavcan.primitive.array.Integer64.1.0"
---| "uavcan.primitive.array.Integer8.1.0"
---| "uavcan.primitive.array.Natural16.1.0"
---| "uavcan.primitive.array.Natural32.1.0"
---| "uavcan.primitive.array.Natural64.1.0"
---| "uavcan.primitive.array.Natural8.1.0"
---| "uavcan.primitive.array.Real16.1.0"
---| "uavcan.primitive.array.Real32.1.0"
---| "uavcan.primitive.array.Real64.1.0"
---| "uavcan.primitive.scalar.Bit.1.0"
---| "uavcan.primitive.scalar.Integer16.1.0"
---| "uavcan.primitive.scalar.Integer32.1.0"
---| "uavcan.primitive.scalar.Integer64.1.0"
---| "uavcan.primitive.scalar.Integer8.1.0"
---| "uavcan.primitive.scalar.Natural16.1.0"
---| "uavcan.primitive.scalar.Natural32.1.0"
---| "uavcan.primitive.scalar.Natural64.1.0"
---| "uavcan.primitive.scalar.Natural8.1.0"
---| "uavcan.primitive.scalar.Real16.1.0"
---| "uavcan.primitive.scalar.Real32.1.0"
---| "uavcan.primitive.scalar.Real64.1.0"
---| "uavcan.register.Access.Request.1.0"
---| "uavcan.register.Access.Response.1.0"
---| "uavcan.register.List.Request.1.0"
---| "uavcan.register.List.Response.1.0"
---| "uavcan.register.Name.1.0"
---| "uavcan.register.Value.1.0"
---| "uavcan.si.unit.acceleration.Scalar.1.0"
---| "uavcan.si.unit.acceleration.Vector3.1.0"
---| "uavcan.si.unit.angle.Quaternion.1.0"
---| "uavcan.si.unit.angle.Scalar.1.0"
---| "uavcan.si.unit.angular_acceleration.Scalar.1.0"
---| "uavcan.si.unit.angular_acceleration.Vector3.1.0"
---| "uavcan.si.unit.angular_velocity.Scalar.1.0"
---| "uavcan.si.unit.angular_velocity.Vector3.1.0"
---| "uavcan.si.unit.duration.Scalar.1.0"
---| "uavcan.si.unit.duration.WideScalar.1.0"
---| "uavcan.si.unit.electric_charge.Scalar.1.0"
---| "uavcan.si.unit.electric_current.Scalar.1.0"
---| "uavcan.si.unit.energy.Scalar.1.0"
---| "uavcan.si.unit.force.Scalar.1.0"
---| "uavcan.si.unit.force.Vector3.1.0"
---| "uavcan.si.unit.frequency.Scalar.1.0"
---| "uavcan.si.unit.length.Scalar.1.0"
---| "uavcan.si.unit.length.Vector3.1.0"
---| "uavcan.si.unit.length.WideScalar.1.0"
---| "uavcan.si.unit.length.WideVector3.1.0"
---| "uavcan.si.unit.luminance.Scalar.1.0"
---| "uavcan.si.unit.magnetic_field_strength.Scalar.1.0"
---| "uavcan.si.unit.magnetic_field_strength.Scalar.1.1"
---| "uavcan.si.unit.magnetic_field_strength.Vector3.1.0"
---| "uavcan.si.unit.magnetic_field_strength.Vector3.1.1"
---| "uavcan.si.unit.magnetic_flux_density.Scalar.1.0"
---| "uavcan.si.unit.magnetic_flux_density.Vector3.1.0"
---| "uavcan.si.unit.mass.Scalar.1.0"
---| "uavcan.si.unit.power.Scalar.1.0"
---| "uavcan.si.unit.pressure.Scalar.1.0"
---| "uavcan.si.unit.temperature.Scalar.1.0"
---| "uavcan.si.unit.torque.Scalar.1.0"
---| "uavcan.si.unit.torque.Vector3.1.0"
---| "uavcan.si.unit.velocity.Scalar.1.0"
---| "uavcan.si.unit.velocity.Vector3.1.0"
---| "uavcan.si.unit.voltage.Scalar.1.0"
---| "uavcan.si.unit.volume.Scalar.1.0"
---| "uavcan.si.unit.volumetric_flow_rate.Scalar.1.0"
---| "uavcan.time.GetSynchronizationMasterInfo.Request.0.1"
---| "uavcan.time.GetSynchronizationMasterInfo.Response.0.1"
---| "uavcan.time.Synchronization.1.0"
---| "uavcan.time.SynchronizedTimestamp.1.0"
---| "uavcan.time.TAIInfo.0.1"
---| "uavcan.time.TimeSystem.0.1"

---@alias CyphalService
---| "uavcan.node.ExecuteCommand.1.0"
---| "uavcan.node.ExecuteCommand.1.1"
---| "uavcan.node.ExecuteCommand.1.2"
---| "uavcan.node.GetInfo.1.0"
---| "uavcan.node.GetTransportStatistics.0.1"
---| "uavcan.register.Access.1.0"
---| "uavcan.register.List.1.0"
---| "uavcan.time.GetSynchronizationMasterInfo.0.1"


---@class CyphalTopic
---@field type CyphalType
---@field port number

---@class LocalCyphalService
---@field type CyphalService
---@field port number
---@field handler fun(req: any): any receives the request, returns the response (may await inside)

---@class CyphalNodeInfoVersion
---@field major number
---@field minor number

---@class CyphalNodeInfo
---@field protocol_version CyphalNodeInfoVersion?
---@field hardware_version CyphalNodeInfoVersion?
---@field software_version CyphalNodeInfoVersion?
---@field software_vcs_revision_id number?
---@field unique_id string?
---@field name string?
---@field software_image_crc number[]?
---@field certificate_of_authenticity string?


---@class CyphalConfig
---@field can CanWorker
---@field node_id number
---@field heartbeat_period number?
---@field tx_timeout number? tx deadline for queued frames, ms (default 200)
---@field tx_cap number?
---@field subscribe table<string, CyphalTopic>?
---@field publish table<string, CyphalTopic>?
---@field node_info CyphalNodeInfo?
---@field services LocalCyphalService[]?

---@class CyphalRequestParams
---@field type CyphalService
---@field server number
---@field port number
---@field timeout number?


---@class CyphalWorker : Worker
CyphalWorker = {}

---@overload fun(self: CyphalWorker, params: CyphalRequestParams, msg: any, callback: fun(res: any, err: string))
---@overload fun(self: CyphalWorker, params: CyphalRequestParams, msg: any): promise<any>
function CyphalWorker:Request(params, msg, callback) end

---@return CyphalWorker
---@param params CyphalConfig
function Cyphal(params) end

-- Tag system (available only when radapter is run with --tags flag)

---@class TagEvent
---@field name string      tag name in "worker:field" form
---@field value any        current value
---@field quality "good" | "comm_fail"
---@field ts number        milliseconds since epoch

---@class TagInfo
---@field value any
---@field quality "good" | "comm_fail"
---@field ts number

---@class TagChanged: Pipable
---@field [string] Pipable  pipe target scoped to one tag: tags.changed["worker:field"]

---@class TagsApi
---@field changed TagChanged  pipe target firing a TagEvent on every tag update; index by name for one tag
tags = {}

---Subscribe to a specific tag by name. Callback fires immediately on each update.
---@param name string
---@param fn fun(ev: TagEvent)
function tags:subscribe(name, fn) end

---Return the last known value, quality and timestamp for a tag, or nil if unknown.
---@param name string
---@return TagInfo?
function tags:get(name) end

---Return the Worker object that owns the tag, or nil if not yet known.
---@param name string
---@return Worker?
function tags:source(name) end
