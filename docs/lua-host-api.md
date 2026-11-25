# Valkron Lua host API surface (binding contract)

This document specifies what Lua scripts can call, so the binding layer
stays a stable contract between the engine and scripts (and matches what
the editor's autocomplete/docs present).

## Environments

- One `sol::state` per `LuaScript` instance (hermetic: base/math/string/table only).
- No `io`, `os`, `package`, `require` — scripts are sandboxed.
- Each instance loads its file fresh at `onStart`; `hasError` disables the
  node after any failure (logged with the script name).

## Globals (`vlk` table)

| API | Signature | Notes |
|-----|-----------|-------|
| `action_down` | `(actionName: string) -> boolean` | False when input is unavailable (headless) |
| `action_pressed` | `(actionName: string) -> boolean` | True only on the transition frame |
| `find_node` | `(name: string) -> NodeHandle?` | Recursive search from the scene root |
| `log_info` / `log_warn` / `log_error` | `(text: string)` | Routes to the engine log |

## `NodeHandle` usertype

Wraps a raw `vlk::Node*`. The hosting script's own handle shares the
node's lifetime; handles from `find_node` must outlive their use — the
binding validates non-null on every call and soft-reports otherwise.

| Member | Description |
|--------|-------------|
| `name` | Node name (string) |
| `child(name)` | `NodeHandle?` — direct children only |
| `emit_signal(name)` | Fire a node signal |
| `connect_signal(name, fn)` | Register a Lua callback for a signal; auto-disconnected at state close |
| `position()` | World position (`vec3`) |
| `set_position(vec3)` | Local position (TransformNode only) |
| `body_position()` | Simulated body position (RigidBodyNode only) |
| `body_set_velocity(vec3)` | Linear velocity via `PhysicsWorld` (needs a live body) |
| `body_apply_impulse(vec3)` | Impulse = Δv·mass, applied through the velocity setter |
| `props` | The script instance's serialized `properties` table (read at start) |

## `vec3` usertype

Fields `x`, `y`, `z`; constructors `(x,y,z)` / `(v) / 3`; arithmetic
`+`, `-`, `*` (scalar), unary minus; `tostring`.

## Script properties

`properties` (the serialized table under `"properties"` in the scene
file) is materialized as `self.props` before `on_start`. Supported leaf
types: booleans, numbers, strings; nested tables for objects; 1-based
arrays for SerializeNode arrays. Nulls are skipped.

## Planned (post-B2)

- Property write-back at destroy (editor edits persist into the scene file)
- `vlk.raycast(from, to)` over `PhysicsWorld::raycast`
- `vlk.play_audio(clip, opts)` over `AudioDevice`
- Editor autocomplete generated from this document
