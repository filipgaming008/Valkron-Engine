#pragma once

#include "RenderDevice.hpp"

#include <cstdint>
#include <functional>

namespace vlk {
namespace render {

/// Creates a VMA buffer, returning the allocation (and the persistently
/// mapped pointer when `outMapped` is non-null and the MAPPED flag is set).
/// Shared buffer-creation helper for every staging/upload path.
VkBuffer createVmaBuffer(VmaAllocator allocator, VkDeviceSize size, VkBufferUsageFlags usage,
                         VmaAllocationCreateFlags allocationFlags, VmaMemoryUsage memoryUsage,
                         VmaAllocation& outAllocation, void** outMapped);

/// Command pool + fenced one-off submit helper for the staging uploads
/// (mesh + texture creation). Every submission allocates one primary command
/// buffer from the pool, records `record`, submits it to the graphics queue
/// with a one-shot fence, waits and frees everything again — the per-upload
/// pattern the mesh/texture paths used before the phase-2 renderer split.
struct UploadPool {
    void init(const RenderDevice& context);
    void shutdown(const RenderDevice& context);

    /// Host-visible, persistently mapped staging buffer for one upload.
    struct StagingBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
    };

    /// Creates a staging buffer of `size` bytes (TRANSFER_SRC, mapped).
    StagingBuffer createStaging(const RenderDevice& context, VkDeviceSize size);
    /// Releases a staging buffer returned by createStaging().
    void destroyStaging(const RenderDevice& context, StagingBuffer& staging);

    /// One-off fenced submission: begin -> record -> end -> submit -> wait.
    void submitImmediate(const RenderDevice& context,
                         const std::function<void(VkCommandBuffer)>& record);

    VkCommandPool pool = VK_NULL_HANDLE;
};

} // namespace render
} // namespace vlk
