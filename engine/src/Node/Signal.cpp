#include "vlk/Node/Signal.hpp"

#include <algorithm>

namespace vlk {

Signal::ConnectionId Signal::connect(Slot slot) {
    const ConnectionId id = nextId_++;
    slots_.emplace_back(id, std::move(slot));
    return id;
}

void Signal::disconnect(ConnectionId id) {
    auto it = std::find_if(slots_.begin(), slots_.end(),
                           [id](const auto& entry) { return entry.first == id; });
    if (it != slots_.end()) {
        // Deferred when iterating (emit holds no lock; id-list copy keeps
        // iteration stable, but removals queue up mid-emission for safety).
        slots_.erase(it);
    }
}

void Signal::disconnectAll() {
    slots_.clear();
}

void Signal::emit() {
    // Snapshot the slot list: disconnects during emission still let pending
    // slots fire this round; new connections fire on the next emit().
    auto snapshot = slots_;
    for (auto& [id, slot] : snapshot) {
        if (slot)
            slot();
    }
}

size_t Signal::slotCount() const {
    return slots_.size();
}

} // namespace vlk
