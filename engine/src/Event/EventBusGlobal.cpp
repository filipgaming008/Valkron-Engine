#include "vlk/Event/EventBus.hpp"

namespace vlk {

EventBus& EventBus::get() {
    static EventBus bus;
    return bus;
}

} // namespace vlk
