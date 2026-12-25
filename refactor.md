This a document by the user to mark down important parts of plan of off-QT migration:
ONLY the part for choosing libraries list is to be edited by agent after user approval

1) Msgs should be passed using a type that is similar to QVariant, but
    * Wrap a LUA value under the hood
    * Provide simple and type-safe ways to convert from/into native types

2) We must investigate and list libraries that will be used to replace QT at different project parts
    * libuv for eventloops (bare C): the one loop — timers, tcp/pipe/udp, spawn, signals, poll;
      also replaces QTimer, the qctrlsignals dep (uv_signal) and the QLocal* TCP/pipe layer
        * Boost can be used for some system primitives where libuv
          has no good equivalent
        * very important to avoid leaking boost headers
        * the used headers must be minimally enough to implement different workers
    * core types: the new Lua-backed message value (see 1) replaces QVariant/QString/
      QByteArray/QLists; std::string/std::filesystem replace QString/QDir/QFile; own JSON
      (json_view is already in use and Qt-free); own signals/QPointer-equivalent
      (weak handle + listener list) replace QObject's lifetime magic
        * for binary: custom object wrapping vector of bytes
        * strings: utf8 everywhere, abolish constant conversions
    * embedded resources: generated C++ tables (scripts, qmlcore runtime.js) instead of
      Qt resources / qt_add_resources / rcc
    * https://github.com/Jacajack/liblightmodbus for Modbus client+server
        * CRC16 already exists in binary_worker.cpp
    * serial port: libuv uv_poll + POSIX termios (hand-rolled, no asio)
    * For CAN we do need some kind of can plugin infra similar to qt, but simpler (socketcan, virtualcan for now only)
        * backend registry name -> factory, loaded statically or via dlopen (own C-ABI, not Qt's
          QCanBusFactory IID); Linux socketcan is an AF_CAN raw socket + uv_poll, can_filter for
          filters; virtualcan is an in-process loopback bus for tests; libcanard stays for Cyphal
    * https://github.com/nodejs/llhttp (already used) + libuv tcp + std::filesystem for the
      HTTP server; own MIME table and URL/query parsing
    * libcurl (multi interface, driven by the libuv loop) for the HTTP client; OpenSSL for TLS
    * libwebsockets for websocket client+server (ships a libuv loop adapter, TLS via OpenSSL)
    * https://github.com/redis/hiredis (already used) + its adapters/libuv.h for the event
      loop adapter instead of QSocketNotifier
    * libuv uv_spawn for the process worker (replaces QProcess)
    * Same goes for SQL: (postgre, sqlite for now only)
        * sqlite3 + libpq used directly, own thin connection/driver layer instead of QSqlDatabase;
          QSQLITE / QPSQL are the only types kept, QMYSQL/QODBC-by-driver-name are dropped
        * both plugins built directly with options to bundle them statically (so`s by default)
    * zlib directly (compress2/uncompress); We may break compat wwith existing peers.
        * we can add lz4 as well
        * zstd as well
    * QT stays for QML only: GUI build (Qt6 Gui/Qml/Quick/Widgets + QML modules) is the only
      place Qt is linked; the headless build has no Qt at all
    * PCRE2 for regex

3) We must cleanup all agent leftovers (design docs, logs etc.)
4) We aim for SIMPLICITY and CONCISENESS - aim for old pre-claude style
5) GUI build is what enables linking with QML part of QT, and is absent from core radapter completely
6) We need to create a simple C-ABI model for plugins, which also auto-checks against minor part of radapter version 3.0.0 for now
    * The entry to all plugins will be an exported function: `RadapterPluginError radapter_plugin_(id)(Instance*)` -> runs the body of plugin and the plugin registeres things needed itself
    * The wrapping macro checks expected version from first method in Instace*::pluginCompatabilityVersion() (the minor version). If not returns the error code
    * Plugin load should be cleanly abstracted in a way that would not cause symbols conflicts

7) Breaking public API is allowed
8) We should provide an option to prefer system libs. By default everything is fetched and compiled on site, exceptions:
    * libpq
    * luajit
9) QRC should be replaced with a custom system that uses ASM on Unix systems and RC on Windows to bundle compressed bytes:
    * the tool is compiled as part of project if needed (can be compiled separately: needed for cross-compile)
    * uses zstd