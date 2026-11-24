#pragma once

#include "Context.hpp"

#include <filesystem>

namespace vlk {
namespace render {

/// Push-constant block for the milestone-2 demo triangle. Vertex stage only:
/// the fragment shader receives the color through a vertex output varying.
struct DemoPushConstants {
    float positions[3][4]; // three vertices as vec4 (xyz used, w unused)
    float color[4];        // RGBA tint forwarded to the fragment stage
};

static_assert(sizeof(DemoPushConstants) == 64,
              "Push-constant block must match the pipeline layout (64 bytes)");

/// Graphics pipeline for the demo triangle: no vertex buffers, dynamic
/// viewport/scissor, SPIR-V modules loaded from files compiled by the build.
struct GraphicsPipeline {
    void init(const Context& context, VkRenderPass renderPass,
              const std::filesystem::path& vertexShaderPath,
              const std::filesystem::path& fragmentShaderPath);
    void shutdown(const Context& context);

    VkPipeline handle = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

} // namespace render
} // namespace vlk
