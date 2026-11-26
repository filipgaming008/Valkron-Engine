#pragma once

#include "RenderDevice.hpp"

#include <array>
#include <vector>

namespace vlk {
namespace render {

/// Number of frames prepared concurrently: one is being recorded/submitted
/// while the GPU still works on the other.
inline constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 2;

/// Per-frame command recording and synchronization primitives: a resettable
/// command pool with one primary command buffer per frame in flight, plus an
/// acquire semaphore and in-flight fence per frame (created signaled so the
/// first frame does not block).
///
/// NOTE: the "render finished" (present-wait) semaphore is NOT per frame — it
/// must be per swapchain image (owned by the pass graph as presentDone) since
/// the presentation engine consumes it per acquired image index.
struct FrameResources {
    void init(const RenderDevice& context);
    void shutdown(const RenderDevice& context);

    VkCommandPool commandPool = VK_NULL_HANDLE;
    std::array<VkCommandBuffer, MAX_FRAMES_IN_FLIGHT> commandBuffers{};
    std::array<VkSemaphore, MAX_FRAMES_IN_FLIGHT> imageAvailable{};
    std::array<VkFence, MAX_FRAMES_IN_FLIGHT> inFlight{};
};

} // namespace render
} // namespace vlk
