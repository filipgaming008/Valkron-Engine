#include "vlk/Event/EventBus.hpp"

#include <algorithm>

namespace vlk {

void EventBus::dispatch() {
    // Move the pending queue out so handlers can post() during dispatch.
    std::vector<std::pair<std::type_index, std::shared_ptr<void>>> pending;
    {
        std::lock_guard lock(queueMutex_);
        pending = std::move(queue_);
        queue_.clear();
    }

    for (auto& [type, event] : pending) {
        std::vector<HandlerId> ids;
        {
            std::lock_guard lock(mutex_);
            auto it = handlers_.find(type);
            if (it == handlers_.end())
                continue;
            ids.reserve(it->second.size());
            for (const auto& slot : it->second)
                ids.push_back(slot.id);
        }

        for (HandlerId id : ids) {
            std::lock_guard lock(mutex_);
            auto it = handlers_.find(type);
            if (it == handlers_.end())
                break;
            bool consumed = false;
            for (auto& slot : it->second) {
                if (slot.id != id)
                    continue;
                consumed = slot.invoke(event.get());
                break;
            }
            if (consumed)
                break;
        }
    }
}

void EventBus::clear() {
    {
        std::lock_guard lock(mutex_);
        handlers_.clear();
    }
    {
        std::lock_guard lock(queueMutex_);
        queue_.clear();
    }
}

} // namespace vlk
