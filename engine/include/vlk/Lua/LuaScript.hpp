#pragma once

#include "vlk/Node/Script.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <memory>
#include <string>

namespace vlk {

/// Node behavior implemented in Lua. The source is loaded from an
/// asset-relative path; each LuaScript instance owns a private lua state and
/// environment table so scripts cannot interfere with each other.
///
/// Callbacks (all optional, resolved once when the script starts):
///     function on_start(self)              -- source loaded, props applied
///     function on_update(self, dt)         -- once per frame
///     function on_physics_update(self, dt) -- at the fixed physics rate
///     function on_destroy(self)            -- before the state is closed
///
/// `self` is a NodeHandle bound to the hosting node and `self.props` mirrors
/// the serialized `properties` tree of this script instance (loaded into the
/// table at start; write-back is a no-op in this milestone). The global `vlk`
/// table exposes engine queries (action_down/action_pressed, find_node,
/// log_info/warn/error) and the `Vec3` usertype provides the math values.
///
/// Scene attachment example (see app/assets/scripts/patrol.lua):
///     {
///       "type": "RigidBodyNode",
///       "name": "Patrol",
///       "scripts": [
///         { "type": "Lua", "sourceFile": "scripts/patrol.lua",
///           "properties": { "amplitude": 1.5, "speed": 2.0 } }
///       ]
///     }
class VLK_API LuaScript : public Script {
public:
    VLK_SERIALIZABLE_NAME("Lua")

    LuaScript();
    explicit LuaScript(std::string sourceFile);
    ~LuaScript() override;

    LuaScript(const LuaScript&) = delete;
    LuaScript& operator=(const LuaScript&) = delete;

    /// Asset-relative path ("scripts/patrol.lua"); resolved against
    /// fs::Paths::assetPath() when the script starts.
    std::string sourceFile;

    // -- Script lifecycle (host node drives these) -----------------------------
    void onStart() override;
    void onUpdate(float dt) override;
    void onPhysicsUpdate(float dt) override;
    void onDestroy() override;

    // -- State queries -----------------------------------------------------------
    /// True when the source file was loaded and on_start completed without
    /// raising.
    bool isLoaded() const { return loaded_; }
    /// True when a load or callback error was raised. Failed scripts stop
    /// receiving callbacks and disable their host node (the scene stays alive).
    bool hasError() const { return hasError_; }

    /// Serialized fields of this script instance (exposed via the `self.props`
    /// table in Lua and the editor inspector).
    SerializeNode& properties() { return properties_; }
    const SerializeNode& properties() const { return properties_; }

    /// sourceFile + the properties tree (same tree path on save and load).
    /// Written by hand instead of VLK_SERIALIZABLE_FIELDS because the tree
    /// needs manual in/out rather than a single field visit.
    void vlkSerialize(Serializer& s) override;

private:
    /// Reports `message`, marks the script failed and disables the host node.
    void fail(const std::string& message);

    /// sol2/lua live in the .cpp only (keeps lua headers out of every
    /// includer of this header).
    struct Impl;
    std::unique_ptr<Impl> impl_;

    SerializeNode properties_;
    bool loaded_ = false;
    bool hasError_ = false;
};

} // namespace vlk
