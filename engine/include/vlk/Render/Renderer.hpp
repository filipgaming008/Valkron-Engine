#pragma once

#include "vlk/Core/Defines.hpp"

namespace vlk {

class Window;
class RenderPipeline;
class Serializer;

/// Minimal wrapper around a Vulkan command buffer handed out by
/// Renderer::beginFrame(). The public API stays Vulkan-free; internal renderer
/// code casts native() back to the real VkCommandBuffer handle.
///
/// A returned pointer stays valid until the next beginFrame() call.
class VLK_API CommandBuffer {
public:
    CommandBuffer() = default;
    explicit CommandBuffer(void* handle)
        : handle_(handle) {}

    void* native() const { return handle_; }

private:
    void* handle_ = nullptr;
};

/// RGBA color used for swapchain clears (and the demo triangle tint).
/// Serializes as an [r, g, b, a] array.
struct ClearColor { float r = 0.08f, g = 0.09f, b = 0.12f, a = 1.0f;

    void vlkSerialize(Serializer& s); // defined in Renderer.cpp
};

/// Vulkan renderer facade. Owns the instance, device, surface, memory
/// allocator, swapchain, frame synchronization and the milestone-2 demo
/// pipeline. All Vulkan state lives in src/Render/Vulkan; the public header
/// carries no Vulkan types.
class VLK_API Renderer {
public:
    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    /// Initializes the Vulkan stack for `window`: loader + instance
    /// (with validation in debug builds), window surface, physical/logical
    /// device, VMA allocator, swapchain, per-frame command buffers and sync
    /// objects, plus the demo triangle pipeline. Returns false on failure
    /// (details are logged); hard errors panic.
    bool init(Window& window);

    /// Waits for the GPU and destroys everything in reverse creation order.
    /// Safe to call on a default-constructed or already shut down renderer.
    void shutdown();

    /// Marks the swapchain dirty so the next beginFrame() recreates it.
    /// Hook this up to WindowResized events; main thread only.
    void handleResize();

    /// Acquires the next image and begins recording. Returns a CommandBuffer
    /// to record into, or nullptr when the frame must be skipped (swapchain
    /// out-of-date/suboptimal and was recreated — retry next frame).
    CommandBuffer* beginFrame();

    /// Submits and presents. Must only be called after a successful beginFrame.
    void endFrame();

    void setClearColor(ClearColor color);

    /// Milestone-2 demo: colored triangle via push constants (3 vertices),
    /// scaled to the current framebuffer aspect ratio. Pass 3 positions in NDC.
    void drawDemoTriangle(CommandBuffer* cmd, const float positions[3][4], ClearColor triangleColor);

    /// Milestone-6: replaces the render pipeline (offscreen targets, post
    /// passes, ...). Validates the pipeline first; on error the current
    /// pipeline stays active and false is returned. Must be called on the
    /// main thread; blocks until the GPU is idle while rebuilding.
    bool applyPipeline(const RenderPipeline& pipeline);

    /// The currently active pipeline (data view of what the renderer runs).
    const RenderPipeline& pipeline() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace vlk
