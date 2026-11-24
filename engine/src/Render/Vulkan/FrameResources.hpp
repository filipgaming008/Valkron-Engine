#pragma once

#include "Context.hpp"

#include <array>

namespace vlk {
namespace render {

/// Number of frames prepared concurrently: one is being recorded/submitted
/// while the GPU still works on the other.
inline constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 2;

/// Per-frame command recording and synchronization primitives: a resettable
/// command pool with one primary command buffer per frame in flight, plus
/// acquire/present semaphores and an in-flight fence (created signaled so the
/// first frame does not block).
struct FrameResources {
    void init(const Context& context);
    void shutdown(const Context& context);

    VkCommandPool commandPool = VK_NULL_HANDLE;
    std::array<VkCommandBuffer, MAX_FRAMES_IN_FLIGHT> commandBuffers{};
    std::array<VkSemaphore, MAX_FRAMES_IN_FLIGHT> imageAvailable{};
    std::array<VkSemaphore, MAX_FRAMES_IN_FLIGHT> renderFinished{};
    std::array<VkFence, MAX_FRAMES_IN_FLIGHT> inFlight{};
};

} // namespace render
} // namespace vlk
