# Lua scripting in Valkron

Gameplay logic can be authored as **Lua scripts** attached to nodes — the
same lifecycle hooks as C++ scripts, but editable and reloadable without
recompiling anything. C++ scripts remain first-class for heavy logic; Lua
is the authoring/glue layer (the hybrid model).

## Attaching a script to a node

In a scene file:

```json
{
    "type": "RigidBodyNode",
    "name": "crate",
    "mass": 1.0,
    "scripts": [
        {
            "type": "Lua",
            "sourceFile": "scripts/patrol.lua",
            "properties": { "speed": 2.5 }
        }
    ]
}
```

Or from C++:

```cpp
node->getScript<LuaScript>()->sourceFile = "scripts/patrol.lua";
node->addScript(std::make_unique<LuaScript>("scripts/patrol.lua"));
```

The script file is resolved through the asset system
(`Paths::assetPath(sourceFile)`), so it lives next to scenes/materials.

## Lifecycle

The engine calls the matching global functions when they exist:

```lua
-- scripts/patrol.lua
function on_start(self) end            -- after the node's properties are on self.props
function on_update(self, dt) end       -- per frame
function on_physics_update(self, dt) end
function on_destroy(self) end
```

`self` is the hosting node (see API below). `self.props` is the script's
serialized `properties` table — the same data the scene file and the
editor inspector read and write.

## Host API

Globals under the `vlk` table:

| Function | Description |
|---|---|
| `vlk.action_down(name)` | Named input action currently held |
| `vlk.action_pressed(name)` | Action became held this frame |
| `vlk.find_node(name)` | First node with that name in the scene tree (or nil) |
| `vlk.log_info/warn/error(text)` | Engine log |

`self` / `find_node` node handles:

| Member | Description |
|---|---|
| `name` | Node name |
| `child(name)` | Child handle (or nil) |
| `emit_signal(name)` | Fires a node signal (see the signal graph docs) |
| `connect_signal(name, fn)` | Runs `fn` when the node emits `name` |
| `position()` / `set_position(vec3)` | World / local transform access |
| `body_position()` | Simulated body position (`RigidBodyNode` only) |
| `body_set_velocity(vec3)` | Set linear velocity of the node's body |
| `body_apply_impulse(vec3)` | Apply an impulse (dv·mass) |

`vec3` values behave like vectors: `.x/.y/.z`, arithmetic, `tostring`.

## Error isolation

A script error (syntax, runtime, missing file) never takes down the
engine: the failure is logged with the script name, the node is disabled,
and the scene keeps running. Fix the file, restart the scene, done.

## Environment

Each script instance runs in its own sandboxed environment with only
`base`, `math`, `string` and `table` — no filesystem or OS access. This
keeps mod-style content from doing unsafe things and keeps scripts
hermetically separate from each other.
