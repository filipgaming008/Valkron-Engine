#include "vlk/Lua/LuaScript.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Hash.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Input/InputManager.hpp"
#include "vlk/Lua/ScriptHost.hpp"
#include "vlk/Node/Node.hpp"
#include "vlk/Node/Signal.hpp"
#include "vlk/Node/TransformNode.hpp"
#include "vlk/Physics/PhysicsWorld.hpp"
#include "vlk/Physics/RigidBodyNode.hpp"

#include <sol/sol.hpp>

#include <algorithm>
#include <glm/glm.hpp>

#include <optional>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace vlk {

namespace {

/// Thin wrapper handed to scripts: a non-owning view of a node plus, on the
/// hosting handle, the props table.
///
/// Lifetime: the handle bound as `self` points at the script's host node and
/// dies with the script (same lifetime). Handles produced by
/// vlk.find_node()/NodeHandle:child()/parent() are raw views — they may
/// dangle if the wrapped node leaves the tree mid-run. Scripts are expected
/// to be short-lived demo logic in this milestone; every accessor null-checks
/// its node, but a node destroyed and freed between two Lua calls cannot be
/// detected. Keep find_node results within one frame.
struct NodeHandle {
    Node* node = nullptr;
    sol::table props; // nil unless this is a script's own `self`

    NodeHandle() = default;
    NodeHandle(Node* node_, sol::table props_) : node(node_), props(std::move(props_)) {}
};

/// Soft-failure path for accessor misuse (missing nodes, wrong node types):
/// report and let the script continue with nil/false. Callback raises use
/// LuaScript::fail() instead, which stops the script.
void softReport(LuaScript& owner, const std::string& message) {
    ScriptHost::get().reportError(owner.sourceFile, message);
}

std::string nodeLabel(const Node* node) {
    return node != nullptr ? node->name() : std::string("(null)");
}

// -- Property tree -> Lua table ----------------------------------------------

/// Converts one serialized value into a Lua object (recursing through
/// objects/arrays, which become tables).
sol::object makePropsValue(const SerializeNode& node, sol::state& lua) {
    switch (node.type()) {
    case SerializeNode::Type::Bool:
        return sol::make_object(lua, node.asBool());
    case SerializeNode::Type::Int:
        return sol::make_object(lua, node.asInt());
    case SerializeNode::Type::Float:
        return sol::make_object(lua, node.asFloat());
    case SerializeNode::Type::String:
        return sol::make_object(lua, node.asString());
    case SerializeNode::Type::Object:
    case SerializeNode::Type::Array: {
        sol::table table = lua.create_table();
        if (node.isObject()) {
            for (const auto& [key, child] : node.asObject()) {
                if (!child.isNull())
                    table[key] = makePropsValue(child, lua);
            }
        } else {
            int index = 1; // Lua arrays are 1-based
            for (const SerializeNode& element : node.asArray()) {
                if (!element.isNull())
                    table[index] = makePropsValue(element, lua);
                ++index;
            }
        }
        return sol::make_object(lua, table);
    }
    case SerializeNode::Type::Null:
    default:
        return sol::make_object(lua, sol::lua_nil);
    }
}

/// Fills `out` with the contents of a serialized object/array tree. Null
/// values are skipped (absent properties stay nil in the table).
void writePropsToTable(const SerializeNode& node, sol::state& lua, sol::table& out) {
    if (node.isObject()) {
        for (const auto& [key, child] : node.asObject()) {
            if (!child.isNull())
                out[key] = makePropsValue(child, lua);
        }
    } else if (node.isArray()) {
        int index = 1;
        for (const SerializeNode& element : node.asArray()) {
            if (!element.isNull())
                out[index] = makePropsValue(element, lua);
            ++index;
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Impl — the sol2 state and everything lua lives behind
// ---------------------------------------------------------------------------

struct LuaScript::Impl {
    sol::state lua;
    sol::environment env;   // fresh environment inheriting the globals
    sol::object self;       // NodeHandle usertype bound to the host node
    sol::function startFn;  // optional callbacks resolved once at start
    sol::function updateFn;
    sol::function physicsFn;
    sol::function destroyFn;
    /// Lua signal handlers connected via NodeHandle:connect_signal; the
    /// connections are dropped before the state closes.
    std::vector<std::pair<std::string, Signal::ConnectionId>> signalConnections;

    void setup(LuaScript& owner);
    void resolveCallbacks();

    template <typename... Args>
    void call(LuaScript& owner, sol::function& fn, Args&&... args) {
        // Failed scripts stop receiving callbacks entirely.
        if (owner.hasError_ || !fn.valid())
            return;
        sol::protected_function_result result = fn(self, std::forward<Args>(args)...);
        if (!result.valid())
            owner.fail(result.get<sol::error>().what());
    }

private:
    void registerVec3();
    void registerHostApi(LuaScript& owner);
};

void LuaScript::Impl::setup(LuaScript& owner) {
    // A hermetic standard library: no io/os/package, so scripts cannot touch
    // the filesystem or the host process.
    lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table);

    env = sol::environment(lua, sol::create, lua.globals());

    registerVec3();
    registerHostApi(owner);

    // vlk — the process-wide host API table.
    sol::table vlk = lua.create_table();
    vlk.set_function("action_down", [](const std::string& action) -> bool {
        InputManager* input = ScriptHost::get().input();
        return input != nullptr && input->isActionDown(StringId(fnv1a64(action)));
    });
    vlk.set_function("action_pressed", [](const std::string& action) -> bool {
        InputManager* input = ScriptHost::get().input();
        return input != nullptr && input->wasActionPressed(StringId(fnv1a64(action)));
    });
    vlk.set_function("find_node", [](const std::string& name) -> std::optional<NodeHandle> {
        Node* root = ScriptHost::get().sceneRoot();
        if (root == nullptr)
            return std::nullopt;
        if (Node* found = root->findChild(name, true)) {
            NodeHandle handle;
            handle.node = found;
            return handle;
        }
        return std::nullopt;
    });
    vlk.set_function("log_info", [](const std::string& text) { VLK_LOG_INFO("[lua] {}", text); });
    vlk.set_function("log_warn", [](const std::string& text) { VLK_LOG_WARN("[lua] {}", text); });
    vlk.set_function("log_error", [](const std::string& text) { VLK_LOG_ERROR("[lua] {}", text); });
    env["vlk"] = vlk;

    // self — the hosting node plus the props table built from the serialized
    // property tree. Write-back from Lua is a no-op in this milestone.
    sol::table props = lua.create_table();
    writePropsToTable(owner.properties_, lua, props);
    NodeHandle handle(&owner.node(), props);
    self = sol::make_object(lua, handle);
    env["self"] = self;
}

void LuaScript::Impl::resolveCallbacks() {
    startFn = env["on_start"];
    updateFn = env["on_update"];
    physicsFn = env["on_physics_update"];
    destroyFn = env["on_destroy"];
}

// -- Vec3 usertype ------------------------------------------------------------

void LuaScript::Impl::registerVec3() {
    lua.new_usertype<glm::vec3>(
        "Vec3",
        "x", &glm::vec3::x,
        "y", &glm::vec3::y,
        "z", &glm::vec3::z,
        "new", sol::constructors<glm::vec3(), glm::vec3(float, float, float)>(),
        sol::meta_function::addition,
            [](const glm::vec3& a, const glm::vec3& b) { return a + b; },
        sol::meta_function::subtraction,
            [](const glm::vec3& a, const glm::vec3& b) { return a - b; },
        sol::meta_function::unary_minus,
            [](const glm::vec3& a) { return -a; },
        sol::meta_function::multiplication,
            sol::overload([](const glm::vec3& a, float scalar) { return a * scalar; },
                          [](float scalar, const glm::vec3& a) { return a * scalar; }),
        sol::meta_function::to_string,
            [](const glm::vec3& v) {
                return std::format("vec3({:.3f}, {:.3f}, {:.3f})", v.x, v.y, v.z);
            });
}

// -- NodeHandle usertype --------------------------------------------------------

void LuaScript::Impl::registerHostApi(LuaScript& owner) {
    // Capture `&owner` only: `owner` outlives the registration and the
    // stored lambdas must not reference any stack-local object.
    lua.new_usertype<NodeHandle>(
        "NodeHandle",
        "props",
            sol::property([](NodeHandle& handle) -> sol::object {
                // find_node handles carry no props table; nil reads cleanly.
                if (!handle.props.valid())
                    return sol::lua_nil;
                return handle.props;
            }),
        "name",
            [](NodeHandle& handle) -> std::string {
                return handle.node != nullptr ? handle.node->name() : std::string();
            },
        "child",
            [](NodeHandle& handle, const std::string& name) -> std::optional<NodeHandle> {
                if (handle.node == nullptr)
                    return std::nullopt;
                if (Node* child = handle.node->findChild(name, false)) {
                    NodeHandle found;
                    found.node = child;
                    return found;
                }
                return std::nullopt;
            },
        "parent",
            [](NodeHandle& handle) -> std::optional<NodeHandle> {
                if (handle.node == nullptr || handle.node->parent() == nullptr)
                    return std::nullopt;
                NodeHandle parent;
                parent.node = handle.node->parent();
                return parent;
            },
        "emit_signal",
            [](NodeHandle& handle, const std::string& name) {
                if (handle.node != nullptr)
                    handle.node->emitSignal(name);
            },
        "connect",
            [&owner](NodeHandle& handle, const std::string& targetName,
                     const std::string& signalName,
                     const std::string& slotName) -> bool {
                Node* root = ScriptHost::get().sceneRoot();
                if (handle.node == nullptr || root == nullptr) {
                    softReport(owner, "connect(): no scene root to resolve target '" +
                                          targetName + "'");
                    return false;
                }
                Node* target = root->findChild(targetName, true);
                if (target == nullptr) {
                    softReport(owner, "connect(): target node '" + targetName +
                                          "' not found");
                    return false;
                }
                handle.node->connect(target, signalName, slotName);
                return true;
            },
        "connect_signal",
            [&owner](NodeHandle& handle, const std::string& name, sol::function fn) -> bool {
                if (handle.node == nullptr || !fn.valid())
                    return false;
                // Protected call: a raising handler is reported and stops the
                // script instead of unwinding through C++. Everything is
                // captured by value — the slot may outlive this call frame.
                sol::protected_function handler = std::move(fn);
                const std::string scriptName = owner.sourceFile;
                Signal::ConnectionId id = handle.node->signal(name).connect(
                    [&owner, scriptName, handler]() {
                        sol::protected_function_result result = handler();
                        if (!result.valid())
                            owner.fail(result.get<sol::error>().what());
                    });
                owner.impl_->signalConnections.emplace_back(name, id);
                return true;
            },
        // -- Transform access ----------------------------------------------------
        "position",
            [&owner](NodeHandle& handle) -> std::optional<glm::vec3> {
                if (auto* transform = dynamic_cast<TransformNode*>(handle.node))
                    return transform->worldPosition();
                softReport(owner, "position(): node '" + nodeLabel(handle.node) +
                                      "' has no transform");
                return std::nullopt;
            },
        "set_position",
            [&owner](NodeHandle& handle, glm::vec3 position) -> bool {
                if (auto* transform = dynamic_cast<TransformNode*>(handle.node)) {
                    transform->setPosition(position);
                    return true;
                }
                softReport(owner, "set_position(): node '" + nodeLabel(handle.node) +
                                      "' has no transform");
                return false;
            },
        // -- RigidBodyNode access --------------------------------------------------
        // Only valid when the wrapped node is an RigidBodyNode; anything else
        // reports and returns nil/false. body_position() reflects the last
        // transform sync (RigidBodyNode writes the simulated body transform
        // back onto the node every physics tick).
        "body_position",
            [&owner](NodeHandle& handle) -> std::optional<glm::vec3> {
                if (auto* body = dynamic_cast<RigidBodyNode*>(handle.node))
                    return body->worldPosition();
                softReport(owner, "body_position(): node '" + nodeLabel(handle.node) +
                                      "' is not a RigidBodyNode");
                return std::nullopt;
            },
        // Velocity/impulse go through the live PhysicsWorld via the body id
        // the RigidBodyNode exposes.
        "body_set_velocity",
            [&owner](NodeHandle& handle, glm::vec3 velocity) -> bool {
                if (auto* body = dynamic_cast<RigidBodyNode*>(handle.node)) {
                    if (PhysicsWorld* world = PhysicsWorld::get()) {
                        const vlk::PhysicsBodyId id = body->bodyId();
                        if (world->isBodyValid(id)) {
                            world->setLinearVelocity(id, velocity);
                            return true;
                        }
                    }
                }
                softReport(owner, "body_set_velocity(): node '" + nodeLabel(handle.node) +
                                      "' has no live physics body");
                return false;
            },
        "body_apply_impulse",
            [&owner](NodeHandle& handle, glm::vec3 impulse) -> bool {
                if (auto* body = dynamic_cast<RigidBodyNode*>(handle.node)) {
                    if (PhysicsWorld* world = PhysicsWorld::get()) {
                        const vlk::PhysicsBodyId id = body->bodyId();
                        if (world->isBodyValid(id)) {
                            // J = dv * m; reuse the velocity setter via impulse/mass.
                            const glm::vec3 velocity = world->linearVelocity(id);
                            world->setLinearVelocity(id, velocity + impulse / std::max(body->body.mass, 0.001f));
                            return true;
                        }
                    }
                }
                softReport(owner, "body_apply_impulse(): node '" + nodeLabel(handle.node) +
                                      "' has no live physics body");
                return false;
            });
}

// ---------------------------------------------------------------------------
// LuaScript
// ---------------------------------------------------------------------------

// Out-of-line so the header's unique_ptr<Impl> never needs a complete Impl.
LuaScript::LuaScript() = default;

LuaScript::LuaScript(std::string sourceFile_) : sourceFile(std::move(sourceFile_)) {}

LuaScript::~LuaScript() {
    // onDestroy() normally tears the state down; this is the safety net for
    // scripts destroyed without going through the node cascade. Signal
    // connections were already dropped there (or die with the node's Signal
    // storage, which is destroyed before the scripts vector).
    impl_.reset();
}

void LuaScript::fail(const std::string& message) {
    hasError_ = true;
    ScriptHost::get().reportError(sourceFile, message);
    if (hasNode())
        node().setEnabled(false);
}

void LuaScript::onStart() {
    if (!hasNode()) {
        // Not expected: scripts only tick while attached. Fail loudly.
        hasError_ = true;
        VLK_LOG_ERROR("[lua] script '{}': onStart without a host node", sourceFile);
        return;
    }

    if (sourceFile.empty()) {
        fail("no sourceFile set");
        return;
    }

    std::string source;
    if (!fs::readFileText(fs::Paths::assetPath(sourceFile).string(), source)) {
        fail("could not read source file '" + sourceFile + "'");
        return;
    }

    impl_ = std::make_unique<Impl>();
    impl_->setup(*this);

    // Run the script body inside the fresh environment; chunk name is the
    // asset path so load/runtime errors point at the file.
    sol::protected_function_result result =
        impl_->lua.safe_script(source, impl_->env, sol::script_pass_on_error,
                               "@" + sourceFile, sol::load_mode::text);
    if (!result.valid()) {
        fail(result.get<sol::error>().what());
        return;
    }

    impl_->resolveCallbacks();
    loaded_ = true;

    if (impl_->startFn.valid())
        impl_->call(*this, impl_->startFn);
}

void LuaScript::onUpdate(float dt) {
    if (!impl_)
        return;
    impl_->call(*this, impl_->updateFn, dt);
}

void LuaScript::onPhysicsUpdate(float dt) {
    if (!impl_)
        return;
    impl_->call(*this, impl_->physicsFn, dt);
}

void LuaScript::onDestroy() {
    if (!impl_)
        return;

    if (!hasError_ && impl_->destroyFn.valid())
        impl_->call(*this, impl_->destroyFn);

    // Drop lua signal handlers before the state closes (they reference it).
    if (hasNode()) {
        for (const auto& [name, id] : impl_->signalConnections)
            node().signal(name).disconnect(id);
    }
    impl_->signalConnections.clear();

    impl_.reset(); // closes the lua state
}

void LuaScript::vlkSerialize(Serializer& s) {
    s.field("sourceFile", sourceFile);
    if (s.isSaving()) {
        if (!properties_.isNull()) {
            // Deep copy of the property tree under "properties".
            s.raw().findOrCreate("properties") = properties_;
        }
    } else if (const SerializeNode* props = s.raw().find("properties")) {
        properties_ = *props;
    }
}

} // namespace vlk
