# projects/

Applications built on radapter. `scada/` is the schema-driven configurator and
mimic (HMI) editor; `_skeleton/` is the smallest project of the same shape and
the template a new one starts from; `_lib/` is the shared kit both use.

## The idiom: model ↗ cmd ↘ render

A project has one Lua side that owns state and one QML side that draws it.

- **model** — a plain Lua module (`model/`) holds the document: objects, pipes,
  the visualization tree, the undo stack. Nothing in it knows about QML, so it
  is unit-testable headlessly (`tests/logic.lua`) and can be driven from a
  script.
- **cmd** — the view sends intents (`view { … }` messages) to Lua, Lua calls a
  model command and pushes the new state back (`view { … }`).
- **render** — QML binds to the pushed keys only: `model.key`, `model.rows(…)`,
  `model.defaults({…})`. No document logic in JavaScript (`sort`, `insert`,
  `undo` belong to the model).

`view` is the `QML {}` worker: its properties are the QML globals, its `view { }`
calls push keys into the `radapter.model` object (`model[key]`, `model.send(msg)`,
`model.branch(name)`, `model.rows(field[, keyField])`, `model.defaults(values)`,
`model.reset(state)`, `model.event(payload)`).

## Rules

- **Lua owns logic, QML draws.** A QML file holds bindings, gestures and layout
  — not state machines, not document edits.
- **A file stays small**: ~300 lines of QML or ~250 lines of Lua per file. When
  it grows past that, the part that does not touch the screen moves to `model/`
  or `app/`.
- **No comments** — the names carry the meaning (see `../CLAUDE.md`).
- **One key per fact.** A panel's property is a model key (`tuner_params`,
  `nav_position`); a list is a `model.rows` field, never a hand-diffed copy.
- **Commands are messages.** The view says what the operator did
  (`{ duplicate = id }`, `{ move = { id, parent, index } }`), never what the
  document should become.

## Layout

```
projects/<name>/
  <name>.lua         entry: parse args, dispatch a mode (≈30 lines)
  app/config.lua     the GUI mode: create the view, wire the document
  app/run.lua        the headless mode: load a file, build it
  app/test.lua       the golden / logic test mode
  model/*.lua        the document and its commands (pure Lua)
  qml/*.qml          the view (Shell, panels, dialogs)
  tests/*.lua        headless tests of model/ and app/
  goldens/*.json     recorded GUI interactions (QML_Tester replay)
```

## `_lib/` — the kit on disk

| file | what it gives |
|------|---------------|
| `_lib/class.lua` | `class(base)` with `new`, `init`, `is` |
| `_lib/throttle.lua` | `throttle.new(fn, ms)`, `throttle.debounce(fn, ms)` on radapter timers |
| `_lib/watch.lua` | reactive value: `watch(v)`, `:set`, `:get`, `:subscribe`, `:derive` |
| `_lib/diff.lua` | `diff`, `patch`, `equal`, `copy` for nested tables (undo records) |
| `_lib/i18n.lua` | `i18n{ lang, strings, fallback }` with `:fmt` / `:set` |
| `_lib/ui/Form.qml` | a form built from a worker's `--schema` |
| `_lib/ui/Field.qml` | one schema field: label, hint, editor |
| `_lib/ui/Pane.qml` | a titled container |
| `_lib/ui/DockHost.qml` | edge-docking host with floating and minimized panels |
| `_lib/ui/DockablePanel.qml` | a panel hosted by `DockHost` |
| `_lib/ui/Tabs.qml` | tab bar; a panel opens as its own window on demand (`⤢` / Dock back) |
| `_lib/ui/WindowSettings.qml` | window geometry persistence |
| `_lib/ui/DragGhost.qml` | the drag chip both dock components show |

`declare` is not in `_lib` — it is an engine module (`require "declare"`), so
every project and plugin the engine loads has it.

Using the kit from a project:

```lua
package.path = SCRIPT_DIR .. "/../?.lua;" .. package.path
local class = require "_lib.class"
```

```qml
import "../_lib/ui"
Form { schema: root.schemas[root.type]; values: root.values }
```

## Tests

- **Headless** (`tests/*.lua`, run by `radapter <file>.lua`, no display
  needed): model commands, schema validation, anything that is Lua.
  `radapter projects/_skeleton/skeleton.lua test logic` runs a project's own
  logic suite. A test ends with `shutdown()` (or exits non-zero on failure);
  `ctest` picks up every `tests/*.lua` of the engine project.
- **GUI** (`QML_Tester`, offscreen): drive the real QML — `qt:click_item(...)`,
  `qt:set_prop(...)`, `qt:screenshot(...)`, `qt:recording`/`qt:replay` — and
  assert on the pushed model, on widget properties or on a screenshot.
- **Goldens** (`goldens/*.json`): a recorded interaction replayed at speed.
  Record one with
  `radapter --gui --gui-record projects/<name>/goldens/<golden>.json projects/<name>/<name>.lua config ui-no-persist`
  (the `ui-no-persist` argument keeps `QSettings` out of the recording) and
  compare with `radapter projects/<name>/<name>.lua test <golden>`.
- **Engine changes**: `ctest` from the build directory (`build/` headless,
  `build-default/` with the Qt GUI plugin).
