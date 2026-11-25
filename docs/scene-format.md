# Scene file format

Scenes are JSON node trees. Every object is a node: the `"type"` field
selects the class (resolved through the node-type registry — anything
registered with `registerNodeType<T>()` is loadable), the remaining keys
are serialized properties.

```json
{
    "scene": {
        "type": "TransformNode",
        "name": "level-01",
        "children": [
            {
                "type": "CameraNode",
                "name": "camera",
                "position": [3.0, 3.0, 6.0],
                "rotation": [-24.1, 26.5, 0.0],
                "fovDegrees": 60.0
            },
            {
                "type": "RigidBodyNode",
                "name": "crate",
                "position": [0.0, 5.0, 0.0],
                "shape": 0,
                "halfExtents": [0.4, 0.4, 0.4],
                "mass": 1.0,
                "scripts": [
                    { "type": "Lua", "sourceFile": "scripts/patrol.lua" }
                ]
            }
        ]
    }
}
```

## Node fields

| Key | Meaning |
|-----|---------|
| `type` | Registered node-type name (required) |
| `name` | Node name; findable via `findChild` / `vlk.find_node` |
| `enabled` | Skip updates when false |
| `children` | Array of child node objects (recursive) |
| `scripts` | Array of script attachments: `{ "type", ...script fields }` |
| `connections` | Signal wiring: `{ "signal", "to", "slot" }` (target resolved by name within the scene) |
| *everything else* | Node-specific serialized properties (position/rotation/scale for transforms, physics fields for bodies, ...) |

Transforms serialize as `position` (vec3), `rotation` (euler degrees,
x=pitch, y=yaw, z=roll), `scale` (vec3).

## Built-in node types

- `TransformNode` — position/rotation/scale with cached world matrices
- `RigidBodyNode` — physics body (`shape` 0=box/1=sphere, `halfExtents`,
  `radius`, `mass` (0 = static), `kinematic`, `velocity`)
- `CameraNode` — `fovDegrees`, `nearPlane`, `farPlane`, `perspective`
- `AudioSourceNode` — `clip` (asset path), `volume`, `loop`, `pitch`, `autoplay`
- UI: `WidgetNode`, `Panel`, `Button`, `CheckBox`, `Slider`, `ProgressBar`
  (`anchors`/`offsets`, `color`, `visible`, `focusable`)

## Prefabs

Any scene file can be instanced inside another scene (or from code) as a
prefab — a single node that splices the referenced tree in as children:

```json
{
    "type": "TransformNode",
    "name": "spawn_point",
    "children": [
        { "type": "TransformNode", "name": "instance_root" }
    ]
}
```

```cpp
// programmatic instancing
auto enemy = getSceneManager().instantiate("scenes/enemy_prefab.scene");
getRootNode().addChild(enemy);
```

Instanced trees get the prefab's properties; overrides on the instance
root apply without touching the prefab asset.

## Loading

`SceneManager` owns the active scene:

```cpp
scenes.loadScene("scenes/level_01.scene");      // immediate
scenes.changeScene("scenes/main_menu.scene");   // deferred to end of frame
```

Loads go through the asset system (`Paths::assetPath`). Unknown node or
script types log a warning and are skipped, so scenes stay loadable while
modules evolve.
