# Reference benchmark results

- **Date:** 2026-12-26
- **Machine:** AMD Ryzen 9 7900X3D (12C/24T), Linux 7.0.0-48-generic
- **Builds:** `build/` = PUC Lua 5.4.7 (reference), `build-jit/` = LuaJIT 2.1.0-beta3 (`RADAPTER_JIT=ON`)
- **Commands:**

```bash
cmake -B build -G Ninja && cmake --build build -j
cmake -B build-jit -G Ninja -D RADAPTER_JIT=ON && cmake --build build-jit -j
build/bin/radapter     bench/run_all.lua > bench/results-build.txt
build-jit/bin/radapter bench/run_all.lua > bench/results-jit.txt
```

Raw output: [`results-build.txt`](results-build.txt), [`results-jit.txt`](results-jit.txt).
`nodes` below is the number of tables in the message (`depth * width + width`).
`ns`/`µs` are CPU time per message, median of 5 samples.

All tables come from one run. Re-measuring the same code on this machine reproduces the
µs-range rows within ±5%; sub-microsecond rows move by up to ~15% with CPU frequency, so
treat small deltas there as noise. Messages are plain Lua tables passed as `radapter::Value`
by reference: crossing a C++ boundary copies a registry reference, never the tree.

## 1. Pipeline dispatch (pure Lua)

One `pipe()` hop is a Lua function call through `call_all`/`xpcall`; message
depth does not matter because Lua only passes the table reference. A hop that
stamps a field costs ~60% more than the pure dispatch floor.

| case | PUC Lua 5.4 | LuaJIT |
|---|---:|---:|
| stamp chain depth=1 hops=1 | 1.09 µs | ~0 ns* |
| stamp chain depth=1 hops=3 | 2.38 µs | 204.4 ns |
| stamp chain depth=1 hops=5 | 3.71 µs | 570.5 ns |
| stamp chain depth=2 hops=1 | 1.09 µs | 178.2 ns |
| stamp chain depth=2 hops=3 | 2.38 µs | 385.6 ns |
| stamp chain depth=2 hops=5 | 3.71 µs | 562.5 ns |
| stamp chain depth=4 hops=1 | 1.09 µs | 176.6 ns |
| stamp chain depth=4 hops=3 | 2.39 µs | 388.3 ns |
| stamp chain depth=4 hops=5 | 3.70 µs | 599.0 ns |
| stamp chain depth=8 hops=1 | 1.10 µs | 178.6 ns |
| stamp chain depth=8 hops=3 | 2.40 µs | 394.7 ns |
| stamp chain depth=8 hops=5 | 3.72 µs | 575.4 ns |
| unwrap/wrap hop depth=1 | 3.06 µs | 549.7 ns |
| wrap only depth=1 | 796.7 ns | 217.7 ns |
| unwrap only depth=1 | 617.9 ns | 148.7 ns |
| unwrap/wrap hop depth=4 | 3.08 µs | 647.7 ns |
| wrap only depth=4 | 792.2 ns | 217.0 ns |
| unwrap only depth=4 | 612.9 ns | 154.6 ns |
| filter() path depth=1 | 737.5 ns | 174.0 ns |
| filter() path depth=2 | 1.11 µs | 266.5 ns |
| filter() path depth=4 | 1.82 µs | 451.2 ns |
| filter() path depth=8 | 3.23 µs | 790.8 ns |

\* the first LuaJIT row fell into a trace that measured below the clock resolution
in this run; treat it as noise (its siblings are ~177 ns).

PUC: marginal dispatch is **~0.66 µs per hop**, independent of depth
(`hops=5 − hops=1` = 2.62 µs / 4). `wrap`/`unwrap` are O(1) (`set`/`get` on one
key), `filter()` is O(path depth) because it rebuilds the path.

> LuaJIT: rows still deviate from each other by ~20% depending on which trace
> got compiled, and the first `hops=1` row is the fastest of its family. Do not
> read small differences between LuaJIT rows; the PUC column is the stable
> reference.

## 2. C++ <-> Lua message trees

A message is a Lua table handed to the engine by reference (`radapter::Value`).
There is no conversion on the boundary: the cost is the extra-method call plus a
refcounted handle, and it does not depend on the shape of the message.

| case | PUC Lua 5.4 | LuaJIT |
|---|---:|---:|
| extra-method call floor (Noop) | 297.6 ns | 48.2 ns |
| `Sink(table)` depth=1 width=1 nodes=2 | 637.3 ns | 127.5 ns |
| `Sink(table)` depth=2 width=1 nodes=3 | 632.2 ns | 127.2 ns |
| `Sink(table)` depth=4 width=1 nodes=5 | 652.3 ns | 131.1 ns |
| `Sink(table)` depth=2 width=8 nodes=24 | 644.4 ns | 127.0 ns |
| `Sink(table)` depth=1 width=64 nodes=128 | 647.5 ns | 130.4 ns |
| `DeepCached()` depth=2 width=1 nodes=3 | 464.3 ns | 90.2 ns |
| `DeepCached()` depth=1 width=64 nodes=128 | 463.8 ns | 93.6 ns |
| `Roundtrip(table)` depth=2 width=1 nodes=3 | 794.9 ns | 169.8 ns |
| `Roundtrip(table)` depth=1 width=64 nodes=128 | 799.2 ns | 173.5 ns |

All ten shapes in the raw output are flat to within noise: a 128-node tree costs
the same as a 2-node one (~0.65 µs `Sink`, ~0.80 µs `Roundtrip` PUC). The
previous QVariant layer converted every node and paid ~100 µs for a 128-node
message in each direction.

## 3. Pipeline across C++ worker boundaries

Each hop notifies the Lua listener (the same table reference) and calls the next
worker; the message shape never enters the cost.

| case | PUC Lua 5.4 | LuaJIT |
|---|---:|---:|
| depth=1 hops=1 | 3.35 µs | 664.4 ns |
| depth=1 hops=2 | 6.76 µs | 1.33 µs |
| depth=1 hops=3 | 10.17 µs | 2.06 µs |
| depth=2 hops=1 | 3.37 µs | 669.5 ns |
| depth=2 hops=2 | 6.81 µs | 1.36 µs |
| depth=2 hops=3 | 10.22 µs | 2.05 µs |
| depth=4 hops=1 | 3.37 µs | 663.6 ns |
| depth=4 hops=2 | 6.81 µs | 1.32 µs |
| depth=4 hops=3 | 10.18 µs | 2.02 µs |
| depth=8 hops=1 | 3.36 µs | 672.9 ns |
| depth=8 hops=2 | 6.80 µs | 1.34 µs |
| depth=8 hops=3 | 10.13 µs | 2.02 µs |

Marginal cost of one hop is **~3.4 µs flat** (PUC) / **~0.7 µs** (JIT),
independent of depth: fiber dispatch, `call_all`, the Lua handler and the next
worker call.

## 4. Path indexing in Lua

| case | PUC Lua 5.4 | LuaJIT |
|---|---:|---:|
| direct index depth=1 | 137.6 ns | 16.2 ns |
| get() path depth=1 | 385.7 ns | 78.3 ns |
| filter() path depth=1 | 739.6 ns | 187.9 ns |
| direct index depth=2 | 148.5 ns | 14.2 ns |
| get() path depth=2 | 459.3 ns | 91.4 ns |
| filter() path depth=2 | 1.11 µs | 273.8 ns |
| direct index depth=4 | 169.6 ns | 18.6 ns |
| get() path depth=4 | 595.8 ns | 130.7 ns |
| filter() path depth=4 | 1.85 µs | 460.1 ns |
| direct index depth=8 | 213.3 ns | 26.1 ns |
| get() path depth=8 | 868.7 ns | 195.0 ns |
| filter() path depth=8 | 3.22 µs | 837.1 ns |
| wrap('payload') depth=4 | 796.6 ns | 215.1 ns |
| unwrap('payload') depth=4 | 614.3 ns | 150.0 ns |

`get()` costs ~0.09 µs per path segment plus ~0.3 µs fixed (PUC); direct
indexing is ~20 ns/segment. Both are far below a worker hop (3.4 µs).

## 5. Message notification (engine path)

The real notification path (`pipe(bench, handler)` then `bench:EchoCached()`) —
the message reaching the handler is the retained table itself. Columns:

- `notify, no read` — emit to a listener that does nothing;
- `notify + read leaf` — the same, plus walking `a.a…[1]` to the leaf;
- `DeepCached + read leaf` — fetch the cached table and read the leaf, no notify;
- `read leaf (captured msg)` — leaf walk on an already captured message;
- `tostring (msg)` — Lua's default `tostring` on the table (no `__tostring`);
- `pairs over root` — iterate the root level;
- `forward captured msg` / `forward fresh table` — hand the message to another
  worker (the cached table and a freshly fetched one).

All numbers are PUC Lua 5.4 unless noted. Full LuaJIT rows are in
[`results-jit.txt`](results-jit.txt); they are ~5x lower for notify
(~575 ns) and forwarding (~115 ns).

| nodes | notify, no read | notify + read | DeepCached + read | read leaf | tostring | pairs | forward |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 2 | 2.93 µs | 3.03 µs | 526.6 ns | 91.1 ns | 188.0 ns | 229.7 ns | 331.5 ns |
| 3 | 2.93 µs | 3.03 µs | 532.6 ns | 101.8 ns | 187.7 ns | 228.2 ns | 330.7 ns |
| 4 | 2.93 µs | 3.04 µs | 544.9 ns | 112.5 ns | 187.8 ns | 229.0 ns | 331.4 ns |
| 5 | 2.94 µs | 3.06 µs | 555.4 ns | 123.5 ns | 187.6 ns | 228.8 ns | 332.1 ns |
| 7 | 2.94 µs | 3.09 µs | 579.0 ns | 145.5 ns | 188.0 ns | 229.7 ns | 332.6 ns |
| 16 | 2.95 µs | 3.03 µs | 525.1 ns | 91.0 ns | 187.8 ns | 669.5 ns | 332.7 ns |
| 24 | 2.94 µs | 3.05 µs | 532.5 ns | 101.9 ns | 186.9 ns | 667.8 ns | 330.5 ns |
| 128 | 2.94 µs | 3.04 µs | 525.3 ns | 91.3 ns | 189.2 ns | 4.19 µs | 332.6 ns |
| 96 | 2.92 µs | 3.05 µs | 535.3 ns | 101.9 ns | 188.7 ns | 2.20 µs | 330.5 ns |
| 64 | 2.93 µs | 3.04 µs | 545.6 ns | 112.8 ns | 186.9 ns | 1.18 µs | 330.2 ns |

What the table says:

- **Notification is O(1).** `notify, no read` is ~2.93 µs for every message
  shape — fiber entry, `call_all` and the Lua handler. Reading a leaf adds
  ~0.1 µs (and the leaf walk itself is ~90-145 ns, i.e. ~10-20 ns per level).
- **Forwarding is flat** at ~332 ns regardless of shape, because the table is
  passed by reference.
- **`pairs` over the root is O(width)**: 64 keys cost 4.19 µs. That is plain
  Lua table iteration; narrow/deep roots stay at ~229 ns.
- **`tostring`** is Lua's default (a table has no `__tostring`); JSON
  serialization is an explicit `json_encode` call and is not measured here.
- `DeepCached + read leaf` (0.53-0.58 µs) is the pure Lua-side cost with no
  notification.

### Forwarding through real workers (`bench_conversion.lua`)

Same message (depth 2, width 4, 12 nodes), the sender builds the Lua table once:

| case | PUC | LuaJIT |
|---|---:|---:|
| `Echo(msg)`: notify listeners | 3.32 µs | 707.0 ns |
| …listener forwards to another worker (1 hop) | 3.75 µs | 782.5 ns |
| …two worker hops | 4.09 µs | 894.3 ns |

An extra hop through a worker costs **~0.35-0.43 µs** (PUC) / **~0.1 µs** (JIT),
independent of the message size.

## Takeaways

1. **Message shape does not cost anything on the boundary.** A message is a Lua
   table passed by reference; a 128-node tree crosses a worker boundary in the
   same ~0.65 µs as a 2-node one.
2. **A worker hop is ~3.4 µs flat** (PUC), dominated by fiber dispatch and the
   Lua handler, not by the message.
3. **`get()`/`wrap`/`unwrap` are cheap helpers** (~0.1-0.8 µs) compared to a hop;
   `filter()` is O(path depth).
4. **Iterating a wide root with `pairs` is O(width)** — the one pattern that
   scales with message width.
5. **`tostring` on a message is Lua's default**; use `json_encode` explicitly
   when JSON is needed.

## Build flags matrix — static musl build (2026-12-28)

Same machine; musl static-pie build (`RADAPTER_MUSL=ON`, clang-21, `-O3`), the
LTO×mimalloc matrix plus the link-flag experiments. Startup numbers are CPU time
per process (median; 100 runs for the empty cases, 33 for plugin/GUI, offscreen).
The C++ workload is a Lua script doing `json_encode`/`json_decode`, `schema()`
and `set`/`get` (12 runs, median CPU ms).

| build | empty start | `load_plugin(pq)` | `--gui -e shutdown()` | C++ workload | clean build | stripped |
|---|---:|---:|---:|---:|---:|---:|
| no LTO, no mimalloc | 2.45 ms | 6.18 ms | 34.93 ms | 98.2 ms | 22.7 s | 14.20 MB |
| no LTO, mimalloc | 2.55 ms | 6.40 ms | 32.51 ms | 86.8 ms | — | 14.37 MB |
| LTO, no mimalloc | 2.40 ms | 5.95 ms | 34.84 ms | 94.2 ms | — | 14.15 MB |
| LTO, mimalloc | 2.49 ms | 6.08 ms | 32.38 ms | 85.5 ms | 33.7 s | 14.23 MB |

- **LTO** (`RADAPTER_LTO=ON`, ThinLTO): −4 % on the C++ workload without mimalloc,
  −1.5 % with it; no measurable startup effect; clean build +48 %. Measured again on
  the whole benchmark suite (2026-12-30): ~4 % under LuaJIT, ~22 % under PUC Lua (the
  VM itself is LTO'd there), against +18 % (build `-j4`) to +50 % (`-j24`) clean-build
  time and a ~4 % larger binary — `RADAPTER_LTO` was removed from the build.
- **mimalloc**: −9…−12 % on the allocation-heavy workload, −2.4 ms on `--gui`
  (the solo loader allocates through the executable's allocator); empty start is
  ~0.1 ms slower.
- `bench/run_all.lua` (LuaJIT interpreter bound) shows nothing above noise for
  either flag (21.4–25.4 s total).
- `-Wl,--lto-O3` / `--lto-CGO3` and `-march=x86-64-v3`: no measurable gain
  (the latter costs +0.3 MB and AVX2-only portability). PGO for this build needs
  a musl-built compiler-rt profile runtime (clang's prebuilt archive is glibc);
  `llvm-bolt` is not installed on the build host.

Size-only link flags (on the LTO+mimalloc build; plugins and `--gui` verified):

| change | text | stripped |
|---|---:|---:|
| baseline | 13.68 MB | 14.23 MB |
| `-Wl,--gc-sections` | 12.34 MB | 12.87 MB |
| `-Wl,--icf=all` | 13.48 MB | 14.02 MB |
| `--gc-sections --icf=all` | 12.22 MB | 12.75 MB |
| `-Wl,--pack-dyn-relocs=relr` | — | 13.38 MB |
| all three | — | 11.94 MB (unstripped 14.47 MB, was 17.23) |
| `strip --strip-all` | | 17.23 → 14.23 MB (`.symtab`+`.strtab` = 2.8 MB) |

`--pack-dyn-relocs=relr` needs DT_RELR in the static-pie crt (musl ≥ 1.2.4;
this build is 1.2.6): `.rela.dyn` 862 KB → `.relr.dyn` 8.5 KB.

The musl build applies `-ffunction-sections -fdata-sections` +
`--gc-sections --icf=all --pack-dyn-relocs=relr` (no LTO): the non-LTO binary
drops from text 13.82 → 11.05 MB (stripped 14.37 → 11.58 MB, file 17.07 →
13.76 MB) and starts a little faster — empty 2.53 → 2.23 ms, `load_plugin(pq)`
6.38 → 5.84 ms, `--gui -e shutdown()` 32.88 → 32.37 ms; ctest 33/33, the GUI/pq
plugins load, SDK export list unchanged (608).
