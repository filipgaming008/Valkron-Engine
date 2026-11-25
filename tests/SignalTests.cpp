#include <vlk/Node/Node.hpp>
#include <vlk/Node/Signal.hpp>
#include <vlk/Scene/SceneManager.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/Core/FileSystem.hpp>

#include <gtest/gtest.h>

using namespace vlk;

namespace {
class WireNode : public Node {
public:
    VLK_NODE_TYPE(WireNode, "WireNode")
    using Node::Node;

    int counter = 0;
    std::vector<std::string> log;
};
} // namespace

TEST(Signal, ConnectEmitDisconnect) {
    Signal sig;
    int calls = 0;
    const Signal::ConnectionId id = sig.connect([&] { ++calls; });

    sig.emit();
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(sig.slotCount(), 1u);

    sig.disconnect(id);
    sig.emit();
    EXPECT_EQ(calls, 1);
    EXPECT_TRUE(sig.empty());
}

TEST(Signal, MultipleSlotsRunInOrder) {
    Signal sig;
    std::vector<int> order;
    sig.connect([&] { order.push_back(1); });
    sig.connect([&] { order.push_back(2); });
    sig.connect([&] { order.push_back(3); });
    sig.emit();
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

TEST(Signal, MutationDuringEmitIsSafe) {
    Signal sig;
    int calls = 0;
    sig.connect([&] { ++calls; });
    sig.connect([&] {
        ++calls;
        sig.disconnectAll(); // disconnect while emitting
        sig.connect([&] { ++calls; }); // new slot for NEXT emit
    });
    sig.connect([&] { ++calls; });

    sig.emit();
    EXPECT_EQ(calls, 3); // third slot still ran (id snapshot)
    sig.emit();
    EXPECT_EQ(calls, 4); // only the replacement slot runs
}

TEST(NodeSignals, SignalSlotWiring) {
    auto a = std::make_shared<WireNode>("a");
    auto b = std::make_shared<WireNode>("b");

    a->addSlot("reset", [&] { a->counter = 0; });
    b->addSlot("increment", [&] { b->counter += 1; });

    a->connect(b.get(), "fired", "increment");

    b->counter = 5;
    a->emitSignal("fired");
    EXPECT_EQ(b->counter, 6);

    // Unrelated signals/slots don't interfere.
    a->emitSignal("fired");
    EXPECT_EQ(b->counter, 7);
    b->invokeSlot("increment");
    EXPECT_EQ(b->counter, 8);
}

TEST(NodeSignals, ConnectionSerializationRoundTrip) {
    registerNodeType<WireNode>();

    auto sender = std::make_shared<WireNode>("sender");
    auto receiver = std::make_shared<WireNode>("receiver");
    sender->addChild(receiver);
    sender->connect(receiver.get(), "press", "react");

    // Serialize the sender (records the connection).
    SerializeNode tree;
    tree.makeObject();
    Serializer s(tree, true);
    sender->vlkSerialize(s);
    const std::string json = JsonSerializer::toJson(tree);
    EXPECT_NE(json.find("\"connections\""), std::string::npos);

    // Load into a fresh tree. The load itself recreates the receiver child;
    // slots are code-registered (typically by a script's onStart), so the
    // application binds the "react" slot onto the loaded node, then resolves.
    auto loadedSender = std::static_pointer_cast<WireNode>(
        NodeTypeRegistry::get().createNode("WireNode"));
    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(json, parsed));
    Serializer load(parsed, false);
    loadedSender->vlkSerialize(load);

    auto* loadedReceiver = static_cast<WireNode*>(loadedSender->findChild("receiver", true));
    ASSERT_NE(loadedReceiver, nullptr);
    loadedReceiver->addSlot("react", [loadedReceiver] { loadedReceiver->counter += 1; });
    loadedSender->resolvePendingConnections(*loadedSender);

    loadedReceiver->counter = 0;
    loadedSender->emitSignal("press");
    EXPECT_EQ(loadedReceiver->counter, 1); // connection survived serialization
}

TEST(NodeSignals, SceneFileConnectionsEndToEnd) {
    registerNodeType<WireNode>();

    const std::filesystem::path sceneFile =
        std::filesystem::temp_directory_path() / "vlk_signal_scene.scene";
    ASSERT_TRUE(fs::writeFileText(sceneFile.string(), R"JSON({
        "scene": {
            "type": "WireNode",
            "name": "level",
            "connections": [
                { "signal": "level_started", "to": "counter", "slot": "tick" }
            ],
            "children": [
                { "type": "WireNode", "name": "counter" }
            ]
        }
    })JSON"));

    auto engineRoot = std::make_shared<Node>("engine-root");
    engineRoot->startTree();
    SceneManager& scenes = SceneManager::get();
    scenes.init(engineRoot.get());
    ASSERT_TRUE(scenes.loadScene(sceneFile));

    auto* level = static_cast<WireNode*>(scenes.currentScene());
    auto* counter = static_cast<WireNode*>(level->findChild("counter"));
    ASSERT_NE(counter, nullptr);

    counter->addSlot("tick", [&counter] { counter->counter += 1; });

    counter->counter = 10;
    level->emitSignal("level_started");
    EXPECT_EQ(counter->counter, 11);

    scenes.shutdown();
}
