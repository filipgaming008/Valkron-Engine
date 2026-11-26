#pragma once

#include "RenderDevice.hpp"

#include <filesystem>
#include <vector>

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

/// Graphics pipeline for engine passes: dynamic viewport/scissor, SPIR-V
/// modules loaded from files compiled by the build. The demo triangle uses a
/// 64-byte vertex push-constant block with no vertex buffers; post passes use
/// no push constants and a combined-image-sampler set layout instead; the
/// mesh pipeline adds vertex buffers, a UBO set and a depth test.
struct GraphicsPipeline {
    /// Demo triangle variant: 64-byte vertex-stage push constants, no
    /// descriptor sets.
    void init(const RenderDevice& context, VkRenderPass renderPass,
              const std::filesystem::path& vertexShaderPath,
              const std::filesystem::path& fragmentShaderPath);

    /// General variant: `pushConstantSize` bytes of vertex-stage push
    /// constants (0 = none) plus optional descriptor set layouts (a post pass
    /// hands in its sampled-input set layout here).
    void init(const RenderDevice& context, VkRenderPass renderPass,
              const std::filesystem::path& vertexShaderPath,
              const std::filesystem::path& fragmentShaderPath,
              uint32_t pushConstantSize,
              const std::vector<VkDescriptorSetLayout>& setLayouts = {});

    /// Full variant: explicit vertex input state (`nullptr` = no vertex
    /// buffers/attributes, as the demo triangle needs), optional depth
    /// test/write, and the push-constant stage flags (the mesh pipeline uses
    /// vertex-stage push constants; the tint reaches the fragment stage via
    /// varyings).
    void init(const RenderDevice& context, VkRenderPass renderPass,
              const std::filesystem::path& vertexShaderPath,
              const std::filesystem::path& fragmentShaderPath,
              uint32_t pushConstantSize,
              const std::vector<VkDescriptorSetLayout>& setLayouts,
              const VkPipelineVertexInputStateCreateInfo* vertexInput,
              bool depthTestAndWrite,
              VkShaderStageFlags pushConstantStages = VK_SHADER_STAGE_VERTEX_BIT);

    void shutdown(const RenderDevice& context);

    VkPipeline handle = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

} // namespace render
} // namespace vlk
