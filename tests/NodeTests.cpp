#include <vlk/Core/Hash.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Node/NodeTypeRegistry.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>

#include <gtest/gtest.h>

using namespace vlk;

namespace {

class Recorder {
public:
    std::vector<std::string> events;

    void push(const std::string& tag) { events.push_back(tag); }
};

class TestNode : public Node {
public:
    VLK_NODE_TYPE(TestNode, "TestNode")

    explicit TestNode(const std::string& name, Recorder* recorder = nullptr)
        : Node(name), recorder(recorder) {}
    ~TestNode() override = default;

    int value = 0;
    Recorder* recorder = nullptr;

    void vlkSerializeProperties(Serializer& s) override { s.field("value", value); }

protected:
    void onStart() override {
        if (recorder) recorder->push("start:" + name());
    }
    void onUpdate(float) override {
        if (recorder) recorder->push("update:" + name());
    }
    void onPhysicsUpdate(float) override {
        if (recorder) recorder->push("physics:" + name());
    }
    void onDestroy() override {
        if (recorder) recorder->push("destroy:" + name());
    }
};

class TestScript : public Script {
public:
    VLK_SERIALIZABLE_NAME("TestScript")
    VLK_SERIALIZABLE_FIELDS(strength)

    float strength = 1.0f;
    std::vector<std::string>* events = nullptr;
    std::string nodeName;

    void onStart() override {
        if (events) events->push_back("script-start");
        nodeName = node().name();
    }
    void onUpdate(float) override {
        if (events) events->push_back("script-update");
    }
    void onPhysicsUpdate(float) override {
        if (events) events->push_back("script-physics");
    }
    void onDestroy() override {
        if (events) events->push_back("script-destroy");
    }
};

} // namespace

TEST(NodeHierarchy, AddAndDetach) {
    auto parent = std::make_shared<TestNode>("parent");
    auto child = std::make_shared<TestNode>("child");
    auto grandchild = std::make_shared<TestNode>("grandchild");

    parent->addChild(child);
    child->addChild(grandchild);

    EXPECT_EQ(child->parent(), parent.get());
    EXPECT_EQ(parent->children().size(), 1u);
    EXPECT_TRUE(grandchild->isDescendantOf(parent.get()));
    EXPECT_TRUE(parent->isDescendantOf(parent.get()));
    EXPECT_TRUE(parent->isRoot());
    EXPECT_FALSE(child->isRoot());
    EXPECT_EQ(grandchild->root(), parent.get());

    auto detached = child->detachChild(grandchild.get());
    EXPECT_EQ(detached.get(), grandchild.get());
    EXPECT_TRUE(detached->isRoot());
    EXPECT_FALSE(grandchild->isDescendantOf(parent.get()));
}

TEST(NodeHierarchy, ReparentMovesChild) {
    auto a = std::make_shared<TestNode>("a");
    auto b = std::make_shared<TestNode>("b");
    auto child = std::make_shared<TestNode>("child");

    a->addChild(child);
    b->addChild(child);
    EXPECT_EQ(child->parent(), b.get());
    EXPECT_EQ(a->children().size(), 0u);
    EXPECT_EQ(b->children().size(), 1u);
}

TEST(NodeHierarchy, CycleRejection) {
    auto parent = std::make_shared<TestNode>("parent");
    auto child = std::make_shared<TestNode>("child");
    parent->addChild(child);

    // Reparenting a parent under its own child must fail.
    EXPECT_DEATH(parent->addChild(child), ".*descendant.*");
}

TEST(NodeHierarchy, FindChild) {
    auto root = std::make_shared<TestNode>("root");
    auto a = std::make_shared<TestNode>("alpha");
    auto b = std::make_shared<TestNode>("beta");
    auto hidden = std::make_shared<TestNode>("gamma");

    root->addChild(a);
    a->addChild(b);
    b->addChild(hidden);

    EXPECT_EQ(root->findChild("alpha"), a.get());
    EXPECT_EQ(root->findChild("beta"), nullptr);          // not recursive
    EXPECT_EQ(root->findChild("beta", true), b.get());    // recursive
    EXPECT_EQ(root->findChild("gamma", true), hidden.get());
    EXPECT_EQ(root->findChild("missing"), nullptr);
    EXPECT_EQ(root->findChildByHash(fnv1a64("alpha")), a.get());
}

TEST(NodeLifecycle, StartCascadeRunsChildrenFirst) {
    Recorder rec;
    auto root = std::make_shared<TestNode>("root", &rec);
    auto child = std::make_shared<TestNode>("child", &rec);
    root->addChild(child);

    EXPECT_FALSE(root->isStarted());
    root->startTree();
    EXPECT_TRUE(root->isStarted());
    EXPECT_TRUE(child->isStarted());
    ASSERT_EQ(rec.events.size(), 2u);
    EXPECT_EQ(rec.events[0], "start:child"); // children first
    EXPECT_EQ(rec.events[1], "start:root");
}

TEST(NodeLifecycle, LateAddedChildStartsImmediately) {
    Recorder rec;
    auto root = std::make_shared<TestNode>("root", &rec);
    root->startTree();

    auto late = std::make_shared<TestNode>("late", &rec);
    root->addChild(late);
    EXPECT_TRUE(late->isStarted());
    ASSERT_EQ(rec.events.size(), 2u);
    EXPECT_EQ(rec.events.back(), "start:late");
}

TEST(NodeLifecycle, DestroyCascadeAndDetach) {
    Recorder rec;
    auto root = std::make_shared<TestNode>("root", &rec);
    auto child = std::make_shared<TestNode>("child", &rec);
    root->addChild(child);
    root->startTree();

    rec.events.clear();
    root->destroyTree();
    ASSERT_EQ(rec.events.size(), 2u);
    EXPECT_EQ(rec.events[0], "destroy:child");
    EXPECT_EQ(rec.events[1], "destroy:root");
    EXPECT_FALSE(root->isStarted());
    EXPECT_TRUE(root->isRoot()); // detached from parent (was null anyway)
}

TEST(NodeLifecycle, DetachDestroysSubtree) {
    Recorder rec;
    auto root = std::make_shared<TestNode>("root", &rec);
    auto child = std::make_shared<TestNode>("child", &rec);
    root->addChild(child);
    root->startTree();

    rec.events.clear();
    std::shared_ptr<Node> detached = root->detachChild(child.get());
    EXPECT_EQ(rec.events, std::vector<std::string>{"destroy:child"});
    EXPECT_TRUE(detached != nullptr);
    EXPECT_TRUE(detached->isRoot());
}

TEST(NodeLifecycle, DisabledNodesSkipTicks) {
    auto root = std::make_shared<TestNode>("root");
    auto child = std::make_shared<TestNode>("child");
    root->addChild(child);
    root->startTree();

    Recorder rec;
    static_cast<TestNode&>(*child).recorder = &rec;

    root->update(1.0f);
    EXPECT_EQ(rec.events, (std::vector<std::string>{"update:root", "update:child"}));

    rec.events.clear();
    child->setEnabled(false);
    root->update(1.0f);
    EXPECT_EQ(rec.events, (std::vector<std::string>{"update:root"}));

    rec.events.clear();
    root->physicsUpdate(1.0f / 60.0f);
    EXPECT_EQ(rec.events, (std::vector<std::string>{"physics:root"}));
}

TEST(NodeLifecycle, UpdateIsChildrenFirst) {
    Recorder rec;
    auto root = std::make_shared<TestNode>("root", &rec);
    auto child = std::make_shared<TestNode>("child", &rec);
    root->addChild(child);
    root->startTree();

    rec.events.clear();
    root->update(0.016f);
    ASSERT_EQ(rec.events.size(), 2u);
    EXPECT_EQ(rec.events[0], "update:child");
    EXPECT_EQ(rec.events[1], "update:root");
}

TEST(Scripts, FullLifecycleOnNode) {
    std::vector<std::string> events;
    auto node = std::make_shared<TestNode>("owner");
    auto* script = node->createScript<TestScript>();
    ASSERT_NE(script, nullptr);
    script->events = &events;

    node->startTree();
    EXPECT_EQ(events, (std::vector<std::string>{"script-start"}));
    EXPECT_EQ(script->nodeName, "owner");
    EXPECT_EQ(&script->node(), node.get());

    node->update(0.016f);
    node->physicsUpdate(1.0f / 60.0f);
    EXPECT_EQ(events, (std::vector<std::string>{"script-start", "script-update", "script-physics"}));

    node->destroyTree();
    EXPECT_EQ(events.back(), "script-destroy");
}

TEST(Scripts, LateAttachStartsImmediately) {
    std::vector<std::string> events;
    auto node = std::make_shared<TestNode>("owner");
    node->startTree();

    auto* script = node->createScript<TestScript>();
    script->events = &events;
    EXPECT_EQ(events, (std::vector<std::string>{"script-start"}));
}

TEST(Scripts, DeferredRemoval) {
    std::vector<std::string> events;
    auto node = std::make_shared<TestNode>("owner");
    auto* script = node->createScript<TestScript>();
    script->events = &events;
    node->startTree();

    node->removeScript(script); // deferred
    EXPECT_EQ(node->scripts().size(), 1u);

    node->update(0.016f);
    EXPECT_EQ(node->scripts().size(), 0u);
    EXPECT_EQ(events.back(), "script-destroy");
    EXPECT_FALSE(script->hasNode());
}

TEST(Scripts, TypeQueries) {
    auto node = std::make_shared<TestNode>("owner");
    node->createScript<TestScript>();

    EXPECT_NE(node->getScript<TestScript>(), nullptr);
    EXPECT_EQ(node->getScript<Node>(), nullptr); // Node is not a Script
    EXPECT_EQ(node->getScripts<TestScript>().size(), 1u);
}

TEST(NodeRegistry, CreateViaRegistry) {
    NodeTypeRegistry::get().registerNodeType("TestNode", [] {
        return std::static_pointer_cast<Node>(std::make_shared<TestNode>("default"));
    });
    registerScriptType<TestScript>();

    auto node = NodeTypeRegistry::get().createNode("TestNode");
    ASSERT_NE(node, nullptr);
    EXPECT_EQ(node->vlkTypeName(), std::string("TestNode"));

    auto script = NodeTypeRegistry::get().createScript("TestScript");
    ASSERT_NE(script, nullptr);
    EXPECT_EQ(std::string(script->vlkTypeName()), "TestScript");

    EXPECT_EQ(NodeTypeRegistry::get().createNode("Nope"), nullptr);
    EXPECT_EQ(NodeTypeRegistry::get().createScript("Nope"), nullptr);
    EXPECT_TRUE(NodeTypeRegistry::get().hasNodeType("TestNode"));
    EXPECT_FALSE(NodeTypeRegistry::get().hasNodeType("Nope"));
}

TEST(NodeSerialization, RoundTripTree) {
    NodeTypeRegistry::get().registerNodeType("TestNode", [] {
        return std::static_pointer_cast<Node>(std::make_shared<TestNode>("default"));
    });
    registerScriptType<TestScript>();

    auto root = std::make_shared<TestNode>("root");
    root->value = 11;
    auto* script = root->createScript<TestScript>();
    script->strength = 2.5f;

    auto child = std::make_shared<TestNode>("child");
    child->value = 22;
    root->addChild(child);

    SerializeNode tree;
    tree.makeObject();
    Serializer s(tree, true);
    root->vlkSerialize(s);
    const std::string json = JsonSerializer::toJson(tree);

    // Load into a fresh tree node.
    auto loaded = NodeTypeRegistry::get().createNode("TestNode");
    ASSERT_NE(loaded, nullptr);
    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->name(), "root");
    EXPECT_EQ(static_cast<TestNode*>(loaded.get())->value, 11);
    ASSERT_EQ(loaded->scripts().size(), 1u);
    auto* loadedScript = loaded->getScript<TestScript>();
    ASSERT_NE(loadedScript, nullptr);
    EXPECT_FLOAT_EQ(loadedScript->strength, 2.5f);

    ASSERT_EQ(loaded->children().size(), 1u);
    auto* loadedChild = static_cast<TestNode*>(loaded->children()[0].get());
    EXPECT_EQ(loadedChild->name(), "child");
    EXPECT_EQ(loadedChild->value, 22);
}
