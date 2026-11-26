#include "vlk/Core/EngineContext.hpp"

#include "vlk/Core/Log.hpp"

namespace vlk {

namespace {
EngineContext* sCurrent = nullptr;

/// Fallback handed out when accessed outside the loop: a context whose
/// members are all null. Callers guard on the members they use (the same
/// discipline as the old PhysicsWorld::get() null checks).
EngineContext& emptyContext() {
    static EngineContext sEmpty;
    return sEmpty;
}
} // namespace

EngineContext*& currentContext() {
    return sCurrent;
}

const EngineContext& context() {
    if (sCurrent == nullptr) {
        VLK_LOG_ERROR("vlk::context() accessed outside the application loop; "
                      "returning an empty context (all members null)");
        return emptyContext();
    }
    return *sCurrent;
}

} // namespace vlk
