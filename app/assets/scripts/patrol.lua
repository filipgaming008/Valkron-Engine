-- patrol.lua — Valkron Lua script demo
--
-- Attach to a node in a scene (TransformNode or RigidBodyNode based):
--     "scripts": [
--       { "type": "Lua", "sourceFile": "scripts/patrol.lua",
--         "properties": { "amplitude": 1.5, "speed": 2.0, "axis": "x" } }
--     ]
--
-- On start the script records its node's starting position; every update it
-- wobbles the node around that anchor with a slow sine wave, nudged by the
-- serialized properties (available as self.props).

local amplitude = self.props.amplitude or 0.5 -- meters of wobble
local speed = self.props.speed or 1.0         -- wobble frequency multiplier
local axis = self.props.axis or "x"           -- "x" | "y" | "z"
local time = 0.0
local anchor = nil

local function component(v, name)
    if name == "x" then return v.x end
    if name == "y" then return v.y end
    if name == "z" then return v.z end
    return 0.0
end

function on_start(self)
    anchor = self:position()
    vlk.log_info("patrol: '" .. self:name() .. "' anchored at " .. tostring(anchor))

    -- Signals: connect the node's own signal to a Lua handler...
    self:connect_signal("pinged", function()
        vlk.log_info("patrol: pinged!")
    end)
    -- ...or wire it to another node's named C++ slot (resolved under the
    -- scene root): self:connect("TargetName", "ping", "on_ping")
end

function on_update(self, dt)
    time = time + dt * speed
    local offset = amplitude * math.sin(time)

    local position = Vec3.new(anchor.x, anchor.y, anchor.z)
    position[axis] = component(anchor, axis) + offset
    self:set_position(position)
end

-- on_physics_update(self, dt) runs at the fixed physics rate if defined.
-- For physics-driven motion prefer a RigidBodyNode; once it exposes its live
-- body id, body_set_velocity(Vec3) will drive it from here.
-- function on_physics_update(self, dt) end

function on_destroy(self)
    vlk.log_info("patrol: '" .. self:name() .. "' shutting down")
end
