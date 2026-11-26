#include "GraphicsPipeline.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace vlk {
namespace render {

namespace {

VkShaderModule createShaderModule(VkDevice device, const std::filesystem::path& path) {
    // SPIR-V is produced by the engine build from the GLSL sources under
    // assets/shaders; it is never shipped as source.
    const std::string pathText = path.string();
    if (!fs::fileExists(pathText)) {
        VLK_PANIC("Compiled shader '{}' not found. This file is compiled by the build from "
                  "shaders/triangle.vert / triangle.frag (GLSL); make sure the build (including "
                  "its shader compilation step) has run and that Paths::initFromExecutable() / "
                  "Paths::setBase() point at the asset directory.", pathText);
    }

    std::vector<std::byte> code;
    if (!fs::readFileBytes(pathText, code) || code.empty())
        VLK_PANIC("Failed to read compiled shader '{}'", pathText);
    VLK_VERIFY(code.size() % sizeof(uint32_t) == 0, "SPIR-V code in '{}' is not a multiple of 4 bytes", pathText);

    VkShaderModuleCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = code.size();
    createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());

    VkShaderModule module = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateShaderModule(device, &createInfo, nullptr, &module));
    return module;
}

} // namespace

void GraphicsPipeline::init(const RenderDevice& context, VkRenderPass renderPass,
                            const std::filesystem::path& vertexShaderPath,
                            const std::filesystem::path& fragmentShaderPath) {
    init(context, renderPass, vertexShaderPath, fragmentShaderPath, sizeof(DemoPushConstants), {});
}

void GraphicsPipeline::init(const RenderDevice& context, VkRenderPass renderPass,
                            const std::filesystem::path& vertexShaderPath,
                            const std::filesystem::path& fragmentShaderPath,
                            uint32_t pushConstantSize,
                            const std::vector<VkDescriptorSetLayout>& setLayouts) {
    init(context, renderPass, vertexShaderPath, fragmentShaderPath, pushConstantSize, setLayouts,
         /*vertexInput=*/nullptr, /*depthTestAndWrite=*/false);
}

void GraphicsPipeline::init(const RenderDevice& context, VkRenderPass renderPass,
                            const std::filesystem::path& vertexShaderPath,
                            const std::filesystem::path& fragmentShaderPath,
                            uint32_t pushConstantSize,
                            const std::vector<VkDescriptorSetLayout>& setLayouts,
                            const VkPipelineVertexInputStateCreateInfo* vertexInput,
                            bool depthTestAndWrite,
                            VkShaderStageFlags pushConstantStages) {
    VkDevice device = context.device;

    VkShaderModule vertexModule = createShaderModule(device, vertexShaderPath);
    VkShaderModule fragmentModule = createShaderModule(device, fragmentShaderPath);

    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexModule;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentModule;
    stages[1].pName = "main";

    // Vertex input: callers either hand in a full description (mesh pipeline)
    // or none (geometry comes from push constants).
    VkPipelineVertexInputStateCreateInfo emptyVertexInput{};
    emptyVertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (vertexInput == nullptr)
        vertexInput = &emptyVertexInput;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;

    // Viewport/scissor are dynamic state, set from the framebuffer on draw.
    constexpr std::array<VkDynamicState, 2> dynamicStates = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
    dynamicState.pDynamicStates = dynamicStates.data();

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.pViewports = nullptr;
    viewportState.scissorCount = 1;
    viewportState.pScissors = nullptr;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_FALSE;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    multisampling.sampleShadingEnable = VK_FALSE;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_FALSE;
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.logicOpEnable = VK_FALSE;
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    // Layout: an optional push-constant block (`pushConstantStages`) plus the
    // caller's descriptor set layouts (post passes hand in their sampled-input
    // set; the mesh pipeline its camera UBO set).
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = pushConstantStages;
    pushRange.offset = 0;
    pushRange.size = pushConstantSize;

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.pushConstantRangeCount = pushConstantSize > 0 ? 1u : 0u;
    layoutInfo.pPushConstantRanges = pushConstantSize > 0 ? &pushRange : nullptr;
    layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
    layoutInfo.pSetLayouts = setLayouts.data();

    VLK_VK_CHECK(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout));

    // Depth state: every pipeline needs a valid depth/stencil state because
    // all render passes carry a depth attachment (VUID
    // VkGraphicsPipelineCreateInfo-renderPass-09028); only the mesh pipeline
    // actually tests/writes depth.
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = depthTestAndWrite ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = depthTestAndWrite ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = static_cast<uint32_t>(stages.size());
    pipelineInfo.pStages = stages.data();
    pipelineInfo.pVertexInputState = vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pTessellationState = nullptr;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = layout;
    pipelineInfo.renderPass = renderPass;
    pipelineInfo.subpass = 0;
    pipelineInfo.basePipelineHandle = VK_NULL_HANDLE;
    pipelineInfo.basePipelineIndex = -1;

    VLK_VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &handle));

    // Modules can go away once the pipeline is built.
    vkDestroyShaderModule(device, fragmentModule, nullptr);
    vkDestroyShaderModule(device, vertexModule, nullptr);

    VLK_LOG_INFO("Graphics pipeline created ('{}', '{}')",
                 vertexShaderPath.string(), fragmentShaderPath.string());
}

void GraphicsPipeline::shutdown(const RenderDevice& context) {
    if (handle != VK_NULL_HANDLE) {
        vkDestroyPipeline(context.device, handle, nullptr);
        handle = VK_NULL_HANDLE;
    }
    if (layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(context.device, layout, nullptr);
        layout = VK_NULL_HANDLE;
    }
}

} // namespace render
} // namespace vlk
