#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vlk {

/// Central typed event bus. Publishers post/publish events; listeners receive
/// them. Handlers may consume events (returning true stops propagation for
/// that event instance).
///
/// Usage:
///     auto conn = bus.subscribe<KeyPressed>([](const KeyPressed& e) {
///         return true; // consumed: later handlers won't see it
///     });
///     conn.unsubscribe();  // or let the connection go out of scope
///
/// Immediate dispatch happens via publish(); post() enqueues and dispatch()
/// flushes the queue (called once per frame by the application loop).
class VLK_API EventBus {
public:
    using HandlerId = uint64_t;

    /// Scoped handler connection; unsubscribes on destruction.
    class VLK_API Connection {
    public:
        Connection() = default;
        Connection(EventBus* bus, HandlerId id, std::type_index type)
            : bus_(bus), id_(id), type_(type) {}
        Connection(Connection&& other) noexcept
            : bus_(other.bus_), id_(other.id_), type_(other.type_) {
            other.bus_ = nullptr;
        }
        Connection& operator=(Connection&& other) noexcept {
            if (this != &other) {
                unsubscribe();
                bus_ = std::exchange(other.bus_, nullptr);
                id_ = other.id_;
                type_ = other.type_;
            }
            return *this;
        }
        ~Connection() { unsubscribe(); }

        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        void unsubscribe() {
            if (bus_) {
                bus_->unsubscribe(type_, id_);
                bus_ = nullptr;
            }
        }
        bool valid() const { return bus_ != nullptr; }

    private:
        EventBus* bus_ = nullptr;
        HandlerId id_ = 0;
        std::type_index type_ = typeid(void);
    };

    EventBus() = default;
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    /// Global bus accessor. The engine's platform layer (windowing, input)
    /// routes its events through this instance.
    static EventBus& get();

    /// Subscribes to an event type. Handler signature:
    /// bool(const E&) — return true to consume the event.
    template <typename E>
    Connection subscribe(std::function<bool(const E&)> handler) {
        HandlerId id = nextId_++;
        std::lock_guard lock(mutex_);
        auto& slots = handlers_[std::type_index(typeid(E))];
        slots.push_back(SlotEntry{
            id, [h = std::move(handler)](const void* event) -> bool {
                return h(*static_cast<const E*>(event));
            }});
        return Connection(this, id, std::type_index(typeid(E)));
    }

    /// Convenience overload for lambdas/functors.
    template <typename E, typename F>
        requires std::is_invocable_r_v<bool, F, const E&>
    Connection subscribe(F&& functor) {
        return subscribe<E>(std::function<bool(const E&)>(std::forward<F>(functor)));
    }

    /// Dispatches an event immediately until a handler consumes it.
    template <typename E>
    void publish(const E& event) {
        std::vector<HandlerId> ids;
        {
            std::lock_guard lock(mutex_);
            auto it = handlers_.find(std::type_index(typeid(E)));
            if (it == handlers_.end())
                return;
            const auto& slots = it->second;
            ids.reserve(slots.size());
            for (const auto& slot : slots)
                ids.push_back(slot.id);
        }
        // Dispatch outside the lock; handlers may mutate the bus.
        for (HandlerId id : ids) {
            std::lock_guard lock(mutex_);
            auto it = handlers_.find(std::type_index(typeid(E)));
            if (it == handlers_.end())
                return;
            for (auto& slot : it->second) {
                if (slot.id != id)
                    continue;
                if (slot.invoke(&event))
                    return;
                break;
            }
        }
    }

    /// Enqueues an event for later dispatch (flushed by dispatch()).
    template <typename E>
    void post(const E& event) {
        auto copy = std::make_shared<E>(event);
        std::lock_guard lock(queueMutex_);
        queue_.push_back({std::type_index(typeid(E)), copy});
    }

    /// Flushes the post() queue in posting order.
    void dispatch();

    /// Removes all handlers and pending events.
    void clear();

private:
    struct SlotEntry {
        HandlerId id;
        std::function<bool(const void*)> invoke;
    };

    void unsubscribe(std::type_index type, HandlerId id) {
        std::lock_guard lock(mutex_);
        auto it = handlers_.find(type);
        if (it == handlers_.end())
            return;
        auto& slots = it->second;
        for (auto slotIt = slots.begin(); slotIt != slots.end(); ++slotIt) {
            if (slotIt->id == id) {
                slots.erase(slotIt);
                return;
            }
        }
    }

    friend class Connection;

    std::unordered_map<std::type_index, std::vector<SlotEntry>> handlers_;
    std::vector<std::pair<std::type_index, std::shared_ptr<void>>> queue_;
    std::mutex mutex_;
    std::mutex queueMutex_;
    HandlerId nextId_ = 1;
};

} // namespace vlk
