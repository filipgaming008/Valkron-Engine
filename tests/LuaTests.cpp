#include <vlk/Core/FileSystem.hpp>
#include <vlk/Lua/LuaScript.hpp>
#include <vlk/Lua/ScriptHost.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Node/TransformNode.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

using namespace vlk;

namespace {

/// Writes a script into the temp asset layout (<base>/assets/scripts/) and
/// returns its asset-relative path (what LuaScript::sourceFile stores). The
/// Paths base is set to <temp>/vlk_lua_tests in SetUp, matching the engine
/// rule that assets live under <base>/assets.
std::string writeScript(const std::string& name, const std::string& source) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                      "vlk_lua_tests" / "assets" / "scripts";
    std::filesystem::create_directories(dir);
    const std::filesystem::path file = dir / name;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << source;
    return "scripts/" + name;
}

/// Lifecycle recorder: the script writes distinct positions per callback
/// phase, so the C++ side reads back the order from the host transform.
const char* kRecorderScript = R"lua(
function on_start(self)
    self:set_position(Vec3.new(1, 10, 100))
end

function on_update(self, dt)
    self:set_position(Vec3.new(2, 10, 100))
end

function on_physics_update(self, dt)
    self:set_position(Vec3.new(3, 10, 100))
end

function on_destroy(self)
    self:set_position(Vec3.new(4, 10, 100))
end
)lua";

} // namespace

class LuaScriptTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Headless: null input, a fresh scene root per test.
        ScriptHost::get().clear();
        // TransformNode so scripts can read/move the host position (the
        // recorder/assertion channel for lifecycle order). Nodes are
        // shared_ptr-owned: destroyTree() calls detachFromParent(), which
        // uses shared_from_this().
        root = std::make_shared<TransformNode>("root");
        ScriptHost::get().configure(nullptr, root.get());
        vlk::fs::Paths::setBase(std::filesystem::temp_directory_path() / "vlk_lua_tests");
    }

    void TearDown() override {
        root.reset();
        ScriptHost::get().clear();
    }

    std::shared_ptr<TransformNode> root;
};

TEST_F(LuaScriptTest, LifecycleCallbackOrder) {
    auto* script = root->createScript<LuaScript>(writeScript("order.lua", kRecorderScript));
    root->startTree();

    ASSERT_TRUE(script->isLoaded());
    EXPECT_FALSE(script->hasError());
    // on_start ran (position 1,10,100).
    auto* transform = dynamic_cast<TransformNode*>(root.get());
    ASSERT_NE(transform, nullptr);
    EXPECT_FLOAT_EQ(transform->worldPosition().x, 1.0f);

    root->update(0.016f);
    EXPECT_FLOAT_EQ(transform->worldPosition().x, 2.0f);

    root->physicsUpdate(1.0f / 60.0f);
    EXPECT_FLOAT_EQ(transform->worldPosition().x, 3.0f);

    root->destroyTree();
    EXPECT_FLOAT_EQ(transform->worldPosition().x, 4.0f);
}

TEST_F(LuaScriptTest, PropertiesPopulateSelfProps) {
    const std::string source = R"lua(
function on_start(self)
    -- Types and values must arrive intact.
    assert(self.props.count == 7)
    assert(math.type(self.props.count) == 'integer')
    assert(self.props.ratio == 0.25)
    assert(self.props.label == 'gate')
    assert(self.props.alive == true)
    assert(self.props.path[2] == 2.0)
    assert(self.props.nested.deep == 42)
    self:set_position(Vec3.new(self.props.count, self.props.ratio, self.props.nested.deep))
end
)lua";
    auto* script = root->createScript<LuaScript>(writeScript("props.lua", source));
    script->properties().makeObject();
    script->properties()["count"] = int64_t{7};
    script->properties()["ratio"] = 0.25;
    script->properties()["label"] = "gate";
    script->properties()["alive"] = true;
    script->properties()["path"].push(SerializeNode(1.0));
    script->properties()["path"].push(SerializeNode(2.0));
    script->properties()["path"].push(SerializeNode(3.0));
    script->properties()["nested"]["deep"] = int64_t{42};

    root->startTree();
    EXPECT_FALSE(script->hasError());

    auto* transform = dynamic_cast<TransformNode*>(root.get());
    ASSERT_NE(transform, nullptr);
    EXPECT_FLOAT_EQ(transform->worldPosition().x, 7.0f);
    EXPECT_FLOAT_EQ(transform->worldPosition().y, 0.25f);
    EXPECT_FLOAT_EQ(transform->worldPosition().z, 42.0f);
}

TEST_F(LuaScriptTest, MissingSourceFileFailsSafe) {
    auto* script = root->createScript<LuaScript>();
    script->sourceFile = "scripts/definitely_missing.lua";
    root->startTree();

    EXPECT_FALSE(script->isLoaded());
    EXPECT_TRUE(script->hasError());
    // The node keeps the scene alive: it is disabled, not crashed.
    EXPECT_FALSE(root->isEnabled());

    // Ticks are skipped for failed scripts (and disabled nodes).
    root->update(0.016f);
    root->physicsUpdate(1.0f / 60.0f);
    root->destroyTree();
    SUCCEED();
}

TEST_F(LuaScriptTest, SyntaxErrorFailsSafe) {
    const std::string source = "function on_start(self this is not lua ]]";
    auto* script = root->createScript<LuaScript>(writeScript("broken.lua", source));
    root->startTree();

    EXPECT_TRUE(script->hasError());
    EXPECT_FALSE(script->isLoaded());
    EXPECT_FALSE(root->isEnabled());

    // No crash on subsequent ticks; nothing runs.
    root->update(0.016f);
    root->destroyTree();
    SUCCEED();
}

TEST_F(LuaScriptTest, RuntimeErrorDisablesNode) {
    const std::string source = R"lua(
function on_update(self, dt)
    error('boom during update')
end
)lua";
    auto* script = root->createScript<LuaScript>(writeScript("boom.lua", source));
    root->startTree();
    EXPECT_FALSE(script->hasError()); // on_start is absent, not raising

    root->update(0.016f);
    EXPECT_TRUE(script->hasError());
    EXPECT_FALSE(root->isEnabled());

    // Further updates are skipped for failed scripts.
    root->update(0.016f);
    root->destroyTree();
    SUCCEED();
}

TEST_F(LuaScriptTest, FindNodeResolvesAndReturnsNilForMissing) {
    auto target = std::make_shared<Node>("Target");
    root->addChild(target);

    const std::string source = R"lua(
function on_start(self)
    local missing = vlk.find_node('NoSuchNode')
    assert(missing == nil, 'missing node must be nil')

    local found = vlk.find_node('Target')
    assert(found ~= nil, 'Target must resolve')
    assert(found:name() == 'Target')
    assert(found:child('Nothing') == nil)
    vlk.log_info('find_node OK')
end
)lua";
    auto* script = root->createScript<LuaScript>(writeScript("find.lua", source));
    root->startTree();
    EXPECT_FALSE(script->hasError());
}

TEST_F(LuaScriptTest, Vec3Operators) {
    const std::string source = R"lua(
function on_start(self)
    local a = Vec3.new(1, 2, 3)
    local b = Vec3.new(0.5, 1.0, 1.5)
    local sum = a + b
    assert(sum.x == 1.5 and sum.y == 3.0 and sum.z == 4.5)

    local diff = a - b
    assert(diff.x == 0.5 and diff.y == 1.0 and diff.z == 1.5)

    local scaled = a * 2
    assert(scaled.x == 2.0 and scaled.y == 4.0 and scaled.z == 6.0)
    local premultiplied = 2 * a
    assert(premultiplied.z == 6.0)

    local negated = -a
    assert(negated.x == -1 and negated.z == -3)
    assert(tostring(a) ~= nil)
end
)lua";
    auto* script = root->createScript<LuaScript>(writeScript("vec3.lua", source));
    root->startTree();
    EXPECT_FALSE(script->hasError());
}

TEST_F(LuaScriptTest, ConnectSignalFromLuaFiresCppSlot) {
    auto target = std::make_shared<Node>("Listener");
    root->addChild(target);

    int cppSlotHits = 0;
    target->addSlot("on_ping", [&cppSlotHits] { ++cppSlotHits; });

    const std::string source = R"lua(
function on_start(self)
    -- Wire self's 'ping' signal to the Listener node's C++ slot...
    assert(self:connect('Listener', 'ping', 'on_ping'))
    -- ...and add a lua-side handler on the same signal.
    self:connect_signal('ping', function()
        self:set_position(Vec3.new(9, 0, 0))
    end)
end
)lua";
    auto* script = root->createScript<LuaScript>(writeScript("signal.lua", source));
    root->startTree();
    EXPECT_FALSE(script->hasError());

    root->signal("ping").emit();
    EXPECT_EQ(cppSlotHits, 1);

    auto* transform = dynamic_cast<TransformNode*>(root.get());
    ASSERT_NE(transform, nullptr);
    EXPECT_FLOAT_EQ(transform->worldPosition().x, 9.0f);

    root->destroyTree();
    // The lua handler was disconnected on destroy; emitting must be a no-op
    // for it and must not touch the closed lua state. The C++ slot connection
    // persists (connections are recorded on the node, not per-script).
    root->signal("ping").emit();
    EXPECT_EQ(cppSlotHits, 2);
    SUCCEED();
}

TEST_F(LuaScriptTest, MissingScriptsOnNodesAreSafe) {
    // A script with callbacks absent everywhere must run through the full
    // lifecycle without complaints. Assertions happen before destroyTree():
    // destroyTree destroys the script (scripts live inside their node), so
    // `script` may not be dereferenced afterwards.
    auto* script = root->createScript<LuaScript>(writeScript("empty.lua", "local untouched = 1\n"));
    root->startTree();
    root->update(0.016f);
    root->physicsUpdate(1.0f / 60.0f);

    EXPECT_TRUE(script->isLoaded());
    EXPECT_FALSE(script->hasError());

    root->destroyTree();
}
