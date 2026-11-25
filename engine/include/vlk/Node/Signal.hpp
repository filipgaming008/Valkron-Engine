#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace vlk {

/// A named node signal: multiple slots, disconnectable, safe to disconnect
/// while emitting (removal is deferred until the emission completes).
/// Slots added during an emission are not invoked until the next emit().
class VLK_API Signal {
public:
    using Slot = std::function<void()>;
    using ConnectionId = uint64_t;

    /// Connects a slot; returns a connection id usable with disconnect().
    ConnectionId connect(Slot slot);

    void disconnect(ConnectionId id);
    void disconnectAll();

    /// Invokes every connected slot (order of connection).
    void emit();

    size_t slotCount() const;
    bool empty() const { return slotCount() == 0; }

private:
    std::vector<std::pair<ConnectionId, Slot>> slots_;
    ConnectionId nextId_ = 1;
};

} // namespace vlk
