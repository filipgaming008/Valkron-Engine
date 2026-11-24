#include <vlk/Event/EventBus.hpp>
#include <vlk/Event/EngineEvents.hpp>

#include <gtest/gtest.h>

using namespace vlk;

TEST(EventBus, PublishReachesSubscriber) {
    EventBus bus;
    int hits = 0;
    auto conn = bus.subscribe<WindowClosed>([&](const WindowClosed&) {
        ++hits;
        return false;
    });

    bus.publish(WindowClosed{1});
    EXPECT_EQ(hits, 1);
}

TEST(EventBus, ConsumedStopsPropagation) {
    EventBus bus;
    int first = 0, second = 0;
    auto c1 = bus.subscribe<KeyPressed>([&](const KeyPressed&) {
        ++first;
        return true; // consume
    });
    auto c2 = bus.subscribe<KeyPressed>([&](const KeyPressed&) {
        ++second;
        return false;
    });

    bus.publish(KeyPressed{});
    EXPECT_EQ(first, 1);
    EXPECT_EQ(second, 0); // never reached
}

TEST(EventBus, UnorderedSubscribersAllReceive) {
    EventBus bus;
    int a = 0, b = 0;
    auto c1 = bus.subscribe<MouseScrolled>([&](const MouseScrolled&) { ++a; return false; });
    auto c2 = bus.subscribe<MouseScrolled>([&](const MouseScrolled&) { ++b; return false; });

    bus.publish(MouseScrolled{0, 1.0, 2.0});
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
}

TEST(EventBus, ConnectionUnsubscribes) {
    EventBus bus;
    int hits = 0;
    {
        auto conn = bus.subscribe<WindowResized>([&](const WindowResized&) { ++hits; return false; });
        bus.publish(WindowResized{});
        EXPECT_EQ(hits, 1);
        // conn still alive here
    }
    // conn destroyed -> unsubscribed
    bus.publish(WindowResized{});
    EXPECT_EQ(hits, 1);
}

TEST(EventBus, ExplicitUnsubscribe) {
    EventBus bus;
    int hits = 0;
    auto conn = bus.subscribe<TextTyped>([&](const TextTyped&) { ++hits; return false; });
    conn.unsubscribe();
    EXPECT_FALSE(conn.valid());
    bus.publish(TextTyped{});
    EXPECT_EQ(hits, 0);
}

TEST(EventBus, PostThenDispatch) {
    EventBus bus;
    int hits = 0;
    auto conn = bus.subscribe<MouseMoved>([&](const MouseMoved&) { ++hits; return false; });

    bus.post(MouseMoved{});
    bus.post(MouseMoved{});
    EXPECT_EQ(hits, 0); // not dispatched yet

    bus.dispatch();
    EXPECT_EQ(hits, 2);

    bus.dispatch();
    EXPECT_EQ(hits, 2); // queue was empty
}

TEST(EventBus, PostKeepsOrder) {
    EventBus bus;
    std::vector<int> order;
    auto c1 = bus.subscribe<KeyPressed>([&](const KeyPressed&) { order.push_back(1); return false; });
    auto c2 = bus.subscribe<KeyReleased>([&](const KeyReleased&) { order.push_back(2); return false; });

    bus.post(KeyPressed{});
    bus.post(KeyReleased{});
    bus.post(KeyPressed{});
    bus.dispatch();
    EXPECT_EQ(order, (std::vector<int>{1, 2, 1}));
}

TEST(EventBus, DispatchDuringHandlers) {
    EventBus bus;
    int count = 0;
    auto conn = bus.subscribe<WindowFocusChanged>([&](const WindowFocusChanged&) {
        ++count;
        if (count == 1)
            bus.post(WindowFocusChanged{}); // repost while dispatching
        return false;
    });

    bus.post(WindowFocusChanged{});
    bus.dispatch();
    EXPECT_EQ(count, 1);
    bus.dispatch(); // handles the reposted event
    EXPECT_EQ(count, 2);
}

TEST(EventBus, ClearRemovesHandlersAndQueue) {
    EventBus bus;
    int hits = 0;
    auto conn = bus.subscribe<WindowClosed>([&](const WindowClosed&) { ++hits; return false; });
    bus.post(WindowClosed{});

    bus.clear();
    bus.publish(WindowClosed{});
    bus.dispatch();
    EXPECT_EQ(hits, 0);
}

TEST(EventBus, MoveConnectionTransfersOwnership) {
    EventBus bus;
    int hits = 0;
    auto conn = bus.subscribe<WindowMinimized>([&](const WindowMinimized&) { ++hits; return false; });
    ASSERT_TRUE(conn.valid());

    EventBus::Connection moved = std::move(conn);
    EXPECT_FALSE(conn.valid());
    EXPECT_TRUE(moved.valid());

    bus.publish(WindowMinimized{});
    EXPECT_EQ(hits, 1);
}
