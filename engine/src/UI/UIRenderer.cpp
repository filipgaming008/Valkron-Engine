#include "vlk/UI/UIRenderer.hpp"

// Own Vulkan machinery: the renderer facade's Vulkan objects are private, so
// the UI renderer brings its own pipeline + descriptor + buffer state and only
// consumes the facade's public ImGuiBackendInfo handshake (device, queue,
// final swapchain render pass, runtime generation). Relative include: this TU
// sits in src/UI, the Vulkan helpers in src/Render/Vulkan.
#include "../Render/Vulkan/Context.hpp"
#include "../Render/Vulkan/FrameResources.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Render/Renderer.hpp"

#include <stb_image.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vlk {

namespace {

constexpr float kDefaultFontPixelHeight = 32.0f;
constexpr const char* kDefaultFontAsset = "fonts/DejaVuSans.ttf";

/// Initial ring capacity per frame in flight (UIVertex frames are far smaller
/// in practice; growth doubles from here). Kept 4096-aligned so ring slice
/// offsets stay aligned for mapped-memory flushes.
constexpr VkDeviceSize kInitialVertexCapacity = 1u << 20; // 1 MiB
constexpr VkDeviceSize kVertexCapacityAlign = 4096;

/// Descriptor pool headroom: the white texture, one set per distinct Font,
/// and one per distinct UI texture (nine-slice panels).
constexpr uint32_t kMaxDescriptorSets = 32;

/// Push constants shared by both UI stages: the ortho matrix (vertex) plus
/// the SDF/texture state of the CURRENT draw run (fragment). One push per
/// draw run — SDF shape params live OUTSIDE the 32-byte vertex (see
/// UIBatch::addSdfQuad).
///   shape      = (width, height, cornerRadius, borderWidth) px; shape.x == 0
///                marks a plain textured quad (no SDF shaping).
///   borderColor = the SDF ring color (rgba).
///   flags      = x: texture mode (0 = .r coverage — white/font atlases,
///                1 = full RGBA texture — nine-slice),
///                y: sdf mask (0 = filled, 1 = border ring only).
struct UiPushConstants {
    glm::mat4 ortho;
    glm::vec4 shape;
    glm::vec4 borderColor;
    glm::vec4 flags;
};
static_assert(sizeof(UiPushConstants) == 112, "UI push constants must be 112 bytes");

VkDeviceSize alignCapacity(VkDeviceSize bytes) {
    return (bytes + kVertexCapacityAlign - 1) / kVertexCapacityAlign * kVertexCapacityAlign;
}

/// SPIR-V loader that fails gracefully (the UI pass is optional): missing or
/// unreadable shaders log an error and leave `out` untouched.
bool createShaderModule(VkDevice device, const std::filesystem::path& path,
                        VkShaderModule& out) {
    const std::string pathText = path.string();
    std::vector<std::byte> code;
    if (!fs::readFileBytes(pathText, code) || code.empty()) {
        VLK_LOG_ERROR("UIRenderer: compiled shader '{}' not found or unreadable (it is "
                      "compiled from engine/assets/shaders/ui.vert/ui.frag by the app's "
                      "shader step)",
                      pathText);
        return false;
    }
    VLK_VERIFY(code.size() % sizeof(uint32_t) == 0,
               "SPIR-V code in '{}' is not a multiple of 4 bytes", pathText);

    VkShaderModuleCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = code.size();
    createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());

    VLK_VK_CHECK(vkCreateShaderModule(device, &createInfo, nullptr, &out));
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// UIRenderer::Impl
// ---------------------------------------------------------------------------

struct UIRenderer::Impl {
    // -- Facade handshake ----------------------------------------------------
    Renderer* renderer = nullptr;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    uint32_t graphicsFamily = UINT32_MAX;
    /// The final swapchain render pass the pipeline was created against.
    /// Pipelines are render-pass compatible with the overlay variant of the
    /// pass (same attachment formats/samples, different load ops only), so
    /// draws recorded into either pass work with this pipeline.
    VkRenderPass renderPass = VK_NULL_HANDLE;
    /// Pass-runtime generation the pipeline was built for; the facade bumps
    /// it whenever its render passes are rebuilt (init/resize/pipeline
    /// change) and the UI pipeline must follow (see refreshPipelineRuntime).
    uint32_t runtimeGeneration = 0;

    // -- Own Vulkan objects ---------------------------------------------------
    VmaAllocator allocator = VK_NULL_HANDLE;
    VkCommandPool uploadPool = VK_NULL_HANDLE;

    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    /// Pipelines replaced mid-run (runtime rebuilds) stay alive until
    /// shutdown: submitted command buffers may still reference them.
    std::vector<VkPipeline> retiredPipelines;

    // 1x1 white fallback texture for solid widget quads (R8_UNORM: sampling
    // .r yields 1, so the per-vertex color passes through unchanged).
    VkImage whiteImage = VK_NULL_HANDLE;
    VmaAllocation whiteAllocation = VK_NULL_HANDLE;
    VkImageView whiteView = VK_NULL_HANDLE;
    VkSampler whiteSampler = VK_NULL_HANDLE;
    VkDescriptorSet whiteSet = VK_NULL_HANDLE;

    struct FontGpu {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    std::unordered_map<Font*, FontGpu> fonts;
    /// Fonts uploaded here are kept alive: the map is keyed by Font* and a
    /// destroyed font's address could be reused by a new font otherwise.
    std::vector<std::shared_ptr<Font>> fontKeepAlive;
    std::shared_ptr<Font> defaultFont_;

    /// Host-visible ring of kFrameSlices vertex slices, one per frame in
    /// flight (the same discipline as the renderer's camera UBO: slice N is
    /// only rewritten after the renderer's fence for that frame index
    /// signaled in beginFrame — requires buildFrame() to be called after a
    /// successful beginFrame, see UIRenderer's class comment).
    static constexpr uint32_t kFrameSlices = render::MAX_FRAMES_IN_FLIGHT;
    struct VertexBuffers {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize capacityPerFrame = 0;
    };
    VertexBuffers vertices;
    /// Grown-away generations stay alive until shutdown (in-flight frames may
    /// still sample their contents).
    std::vector<VertexBuffers> retiredVertices;

    struct FrameBatch;

    // -- Per-frame batch -------------------------------------------------------
    struct GlyphRun {
        Font* font = nullptr;
        uint32_t start = 0;  // index into `glyphs`
        uint32_t count = 0;  // vertex count (6 per glyph)
        uint64_t seq = 0;    // append order (interleaves the draw kinds)
    };
    /// One contiguous SDF state (shape + border color + mask mode) in the
    /// quad stream: a draw pushes these per run (uniform-style state outside
    /// the 32-byte vertex — one draw per distinct state, at most one per
    /// shaped quad).
    struct QuadRun {
        uint32_t start = 0;   // first vertex index (into `quads`)
        uint32_t count = 0;   // vertex count
        glm::vec4 shape{};    // (w, h, cornerRadius, borderWidth) px
        glm::vec4 border{};   // ring color
        uint32_t ringOnly = 0; // 1 = border band only
        uint64_t seq = 0;     // append order (interleaves the draw kinds)
    };
    /// Contiguous quads sampling one RGBA texture (nine-slice cells).
    struct TextureRun {
        uint32_t start = 0;
        uint32_t count = 0;
        std::string texture; // asset path (key into `textures`)
        uint64_t seq = 0;
    };
    std::vector<UIVertex> quads;
    std::vector<UIVertex> glyphs;
    std::vector<GlyphRun> runs;
    std::vector<QuadRun> quadRuns;
    std::vector<UIVertex> texQuads;
    std::vector<TextureRun> texRuns;
    uint64_t runSeq_ = 0; // run ordering counter (reset per frame)
    glm::mat4 ortho{1.0f};
    /// True between buildFrame() and record(): record() draws exactly the
    /// batch of the most recent buildFrame.
    bool pendingFrame = false;
    /// Ring slice the current buildFrame wrote and the next record() draws;
    /// advanced by record().
    uint32_t sliceCursor = 0;

    /// A nine-slice texture resolved through the renderer's texture registry
    /// (GPU view + sampler wrapped into our descriptor set) — UI-3.
    struct TextureGpu {
        glm::vec2 size{0.0f};
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint32_t generation = 0; // texture-store epoch the set was wrapped for
    };
    std::unordered_map<std::string, TextureGpu> textures;

    ~Impl() { destroyGpuObjects(); }

    // -- GPU creation helpers ---------------------------------------------------
    bool uploadImageR8(uint32_t width, uint32_t height, const uint8_t* pixels, VkImage& outImage,
                       VmaAllocation& outAllocation, VkImageView& outView,
                       VkSampler& outSampler);
    bool createWhiteTexture();
    bool createPipeline(VkRenderPass targetPass);
    bool createVertexBuffers(VkDeviceSize capacityPerFrame, VertexBuffers& out);
    bool ensureVertexCapacity(VkDeviceSize neededBytesPerFrame);
    FontGpu* ensureFontGpu(Font* font);
    void refreshPipelineRuntime();

    /// Opens/extends a quad run: consecutive quads with the same SDF state
    /// coalesce into one draw.
    void appendQuadRun(std::array<UIVertex, 6> quad, const glm::vec4& shape,
                       const glm::vec4& border, bool ringOnly);
    /// Opens/extends a texture run keyed by the asset path. The texture must
    /// already be resolved (ensureTexture).
    void appendTextureQuad(std::string_view assetPath, std::array<UIVertex, 6> quad);
    /// Lazily resolves a nine-slice texture through the renderer's registry;
    /// returns its pixel size ({0,0} = unavailable).
    glm::vec2 ensureTexture(std::string_view assetPath);

    /// Lazily bakes + returns the shared default font.
    Font* defaultFont() {
        if (!defaultFont_) {
            defaultFont_ = Font::load(kDefaultFontAsset, kDefaultFontPixelHeight);
            if (!defaultFont_)
                VLK_LOG_WARN("UIRenderer: default font '{}' failed to load; text widgets "
                             "render nothing",
                             kDefaultFontAsset);
        }
        return defaultFont_.get();
    }

    VkDescriptorSet allocateDescriptorSet() {
        VkDescriptorSetAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocateInfo.descriptorPool = descriptorPool;
        allocateInfo.descriptorSetCount = 1;
        allocateInfo.pSetLayouts = &setLayout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VLK_VK_CHECK(vkAllocateDescriptorSets(device, &allocateInfo, &set));
        return set;
    }

    void writeSamplerDescriptor(VkDescriptorSet set, VkImageView view, VkSampler sampler) {
        VkDescriptorImageInfo imageInfo{};
        imageInfo.sampler = sampler;
        imageInfo.imageView = view;
        imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    void destroyGpuObjects();
};

/// The production UIBatch: appends into the Impl's per-frame vectors.
struct UIRenderer::Impl::FrameBatch final : UIBatch {
    Impl& impl;

    explicit FrameBatch(Impl& target) : impl(target) {}

    void addQuad(std::array<UIVertex, 6> quad) override {
        impl.appendQuadRun(std::move(quad), glm::vec4(0.0f), glm::vec4(0.0f), false);
    }

    void addSdfQuad(std::array<UIVertex, 6> quad, const glm::vec4& shape,
                    const glm::vec4& borderColor, bool ringOnly) override {
        impl.appendQuadRun(std::move(quad), shape, borderColor, ringOnly);
    }

    glm::vec2 textureSize(std::string_view assetPath) override {
        return impl.ensureTexture(assetPath);
    }

    void addTextureQuad(std::string_view assetPath,
                        std::array<UIVertex, 6> quad) override {
        impl.appendTextureQuad(assetPath, std::move(quad));
    }

    void addGlyphRun(Font& font, std::span<const UIVertex> vertices) override {
        if (vertices.empty())
            return;
        if (!impl.runs.empty() && impl.runs.back().font == &font) {
            impl.runs.back().count += static_cast<uint32_t>(vertices.size());
        } else {
            impl.runs.push_back(
                {&font, static_cast<uint32_t>(impl.glyphs.size()),
                 static_cast<uint32_t>(vertices.size()), impl.runSeq_++});
        }
        impl.glyphs.insert(impl.glyphs.end(), vertices.begin(), vertices.end());
    }

    Font* font() const override { return impl.defaultFont(); }
};

// -- Image upload ---------------------------------------------------------------

/// Uploads an R8_UNORM image (staging copy -> one-off fenced submission, the
/// same pattern as the renderer's texture uploads) plus a view and a
/// clamp-to-edge sampler (linear when the format is filterable).
bool UIRenderer::Impl::uploadImageR8(const uint32_t width, const uint32_t height,
                                     const uint8_t* pixels, VkImage& outImage,
                                     VmaAllocation& outAllocation, VkImageView& outView,
                                     VkSampler& outSampler) {
    VLK_VERIFY(width > 0 && height > 0, "UI image size must be non-empty");
    VLK_VERIFY(pixels != nullptr, "UI image pixels must not be null");

    const VkDeviceSize byteCount = static_cast<VkDeviceSize>(width) * height;

    // 1. Staging buffer (host-visible, persistently mapped).
    void* stagingMapped = nullptr;
    VmaAllocation stagingAllocation = VK_NULL_HANDLE;
    VkBuffer stagingBuffer = VK_NULL_HANDLE;
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = byteCount;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocationInfo{};
        allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                               VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo allocationResult{};
        VLK_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocationInfo, &stagingBuffer,
                                     &stagingAllocation, &allocationResult));
        stagingMapped = allocationResult.pMappedData;
    }
    std::memcpy(stagingMapped, pixels, static_cast<size_t>(byteCount));
    VLK_VK_CHECK(vmaFlushAllocation(allocator, stagingAllocation, 0, byteCount));

    // 2. Device-local image.
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R8_UNORM;
    imageInfo.extent = VkExtent3D{width, height, 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo imageAllocationInfo{};
    imageAllocationInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VLK_VK_CHECK(vmaCreateImage(allocator, &imageInfo, &imageAllocationInfo, &outImage,
                                &outAllocation, nullptr));

    // 3. One-off copy submission: UNDEFINED -> TRANSFER_DST -> SHADER_READ.
    VkCommandBufferAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = uploadPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1;
    VkCommandBuffer uploadCommandBuffer = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkAllocateCommandBuffers(device, &allocateInfo, &uploadCommandBuffer));

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VLK_VK_CHECK(vkBeginCommandBuffer(uploadCommandBuffer, &beginInfo));

    VkImageMemoryBarrier toTransfer{};
    toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = outImage;
    toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(uploadCommandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &toTransfer);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = VkExtent3D{width, height, 1};
    vkCmdCopyBufferToImage(uploadCommandBuffer, stagingBuffer, outImage,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier toShaderRead{};
    toShaderRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toShaderRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toShaderRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toShaderRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShaderRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toShaderRead.image = outImage;
    toShaderRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    toShaderRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toShaderRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(uploadCommandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &toShaderRead);

    VLK_VK_CHECK(vkEndCommandBuffer(uploadCommandBuffer));

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence uploadFence = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateFence(device, &fenceInfo, nullptr, &uploadFence));

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &uploadCommandBuffer;
    VLK_VK_CHECK(vkQueueSubmit(graphicsQueue, 1, &submitInfo, uploadFence));
    VLK_VK_CHECK(vkWaitForFences(device, 1, &uploadFence, VK_TRUE, UINT64_MAX));

    // 4. Cleanup + view + sampler.
    vkDestroyFence(device, uploadFence, nullptr);
    vkFreeCommandBuffers(device, uploadPool, 1, &uploadCommandBuffer);
    vmaDestroyBuffer(allocator, stagingBuffer, stagingAllocation);

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = outImage;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R8_UNORM;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VLK_VK_CHECK(vkCreateImageView(device, &viewInfo, nullptr, &outView));

    VkFormatProperties formatProperties{};
    vkGetPhysicalDeviceFormatProperties(physicalDevice, VK_FORMAT_R8_UNORM, &formatProperties);
    const bool linearFilterable =
        (formatProperties.optimalTilingFeatures &
         VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = linearFilterable ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    samplerInfo.minFilter = samplerInfo.magFilter;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 0.0f;
    VLK_VK_CHECK(vkCreateSampler(device, &samplerInfo, nullptr, &outSampler));

    VLK_LOG_INFO("UI image uploaded ({}x{}, R8_UNORM)", width, height);
    return true;
}

bool UIRenderer::Impl::createWhiteTexture() {
    static const uint8_t whitePixel = 255; // coverage 1 -> color passes through
    if (!uploadImageR8(1, 1, &whitePixel, whiteImage, whiteAllocation, whiteView, whiteSampler))
        return false;

    whiteSet = allocateDescriptorSet();
    writeSamplerDescriptor(whiteSet, whiteView, whiteSampler);
    return true;
}

// -- Pipeline ---------------------------------------------------------------------

/// Graphics pipeline for UI quads/glyphs, created against the facade's final
/// swapchain render pass: triangle list from the UIVertex stream, dynamic
/// viewport/scissor (set per pass by the renderer), no culling, no depth
/// test, premultiplied-free SrcAlpha/OneMinusSrcAlpha blending.
bool UIRenderer::Impl::createPipeline(const VkRenderPass targetPass) {
    VkShaderModule vertexModule = VK_NULL_HANDLE;
    VkShaderModule fragmentModule = VK_NULL_HANDLE;
    if (!createShaderModule(device, fs::Paths::assetPath("shaders/ui.vert.spv"), vertexModule))
        return false;
    if (!createShaderModule(device, fs::Paths::assetPath("shaders/ui.frag.spv"), fragmentModule)) {
        vkDestroyShaderModule(device, vertexModule, nullptr);
        return false;
    }

    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertexModule;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragmentModule;
    stages[1].pName = "main";

    VkVertexInputBindingDescription vertexBinding{};
    vertexBinding.binding = 0;
    vertexBinding.stride = sizeof(UIVertex);
    vertexBinding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::array<VkVertexInputAttributeDescription, 3> vertexAttributes{};
    vertexAttributes[0].location = 0; // pos
    vertexAttributes[0].binding = 0;
    vertexAttributes[0].format = VK_FORMAT_R32G32_SFLOAT;
    vertexAttributes[0].offset = 0;
    vertexAttributes[1].location = 1; // uv
    vertexAttributes[1].binding = 0;
    vertexAttributes[1].format = VK_FORMAT_R32G32_SFLOAT;
    vertexAttributes[1].offset = sizeof(glm::vec2);
    vertexAttributes[2].location = 2; // color
    vertexAttributes[2].binding = 0;
    vertexAttributes[2].format = VK_FORMAT_R32G32B32A32_SFLOAT;
    vertexAttributes[2].offset = 2 * sizeof(glm::vec2);

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &vertexBinding;
    vertexInput.vertexAttributeDescriptionCount =
        static_cast<uint32_t>(vertexAttributes.size());
    vertexInput.pVertexAttributeDescriptions = vertexAttributes.data();

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;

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
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = VK_CULL_MODE_NONE; // quads wind both ways by design
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_FALSE; // UI always draws on top
    depthStencil.depthWriteEnable = VK_FALSE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    depthStencil.stencilTestEnable = VK_FALSE;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.blendEnable = VK_TRUE;
    blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo colorBlend{};
    colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlend.attachmentCount = 1;
    colorBlend.pAttachments = &blendAttachment;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = static_cast<uint32_t>(stages.size());
    pipelineInfo.pStages = stages.data();
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlend;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = pipelineLayout;
    pipelineInfo.renderPass = targetPass;
    pipelineInfo.subpass = 0;
    pipelineInfo.basePipelineIndex = -1;

    VLK_VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr,
                                           &pipeline));

    vkDestroyShaderModule(device, fragmentModule, nullptr);
    vkDestroyShaderModule(device, vertexModule, nullptr);

    VLK_LOG_INFO("UI pipeline created (shaders/ui.vert, shaders/ui.frag)");
    return true;
}

/// Follows the facade's pass-runtime generation: when the renderer rebuilt
/// its render passes (init/resize/pipeline manifest change), the UI pipeline
/// is re-created against the current final pass handle. The replaced pipeline
/// is retired (not destroyed) until shutdown — submitted frames may still
/// reference it. An attempt is made once per generation (no per-frame retry
/// spam when shaders are missing).
void UIRenderer::Impl::refreshPipelineRuntime() {
    if (renderer == nullptr)
        return;
    Renderer::ImGuiBackendInfo info{};
    if (!renderer->getImGuiBackendInfo(info))
        return;
    if (info.runtimeGeneration == runtimeGeneration)
        return;

    runtimeGeneration = info.runtimeGeneration;
    renderPass = static_cast<VkRenderPass>(info.renderPass);
    if (renderPass == VK_NULL_HANDLE)
        return;

    if (pipeline != VK_NULL_HANDLE) {
        retiredPipelines.push_back(pipeline);
        pipeline = VK_NULL_HANDLE;
    }
    createPipeline(renderPass); // logs on failure; draws stay disabled
}

// -- Vertex ring --------------------------------------------------------------------

bool UIRenderer::Impl::createVertexBuffers(const VkDeviceSize capacityPerFrame,
                                           VertexBuffers& out) {
    const VkDeviceSize totalBytes = capacityPerFrame * kFrameSlices;

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = totalBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                           VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo allocationResult{};
    VLK_VK_CHECK(vmaCreateBuffer(allocator, &bufferInfo, &allocationInfo, &out.buffer,
                                 &out.allocation, &allocationResult));
    out.mapped = allocationResult.pMappedData;
    out.capacityPerFrame = capacityPerFrame;
    return true;
}

/// Grows the ring when a frame's batch exceeds the current slice capacity.
/// The previous generation is retired, not destroyed: frames still in flight
/// keep referencing its memory.
bool UIRenderer::Impl::ensureVertexCapacity(const VkDeviceSize neededBytesPerFrame) {
    if (vertices.buffer != VK_NULL_HANDLE && neededBytesPerFrame <= vertices.capacityPerFrame)
        return true;

    const VkDeviceSize newCapacity =
        alignCapacity(std::max<VkDeviceSize>(neededBytesPerFrame * 2, kInitialVertexCapacity));
    VertexBuffers replacement{};
    createVertexBuffers(newCapacity, replacement);
    if (vertices.buffer != VK_NULL_HANDLE)
        retiredVertices.push_back(vertices);
    vertices = replacement;
    return true;
}

// -- Font GPU resources ---------------------------------------------------------------

/// Uploads a font's atlas on first use and binds it to a descriptor set.
/// Called from buildFrame (OUTSIDE any render pass) so the upload submission
/// finishes before the draw that samples it.
UIRenderer::Impl::FontGpu* UIRenderer::Impl::ensureFontGpu(Font* font) {
    if (font == nullptr || !font->valid())
        return nullptr;

    if (auto found = fonts.find(font); found != fonts.end())
        return &found->second;

    const FontBake& bake = font->bake();
    FontGpu gpu{};
    if (!uploadImageR8(bake.width, bake.height, bake.coverage.data(), gpu.image,
                       gpu.allocation, gpu.view, gpu.sampler))
        return nullptr;

    gpu.set = allocateDescriptorSet();
    writeSamplerDescriptor(gpu.set, gpu.view, gpu.sampler);

    // Keep the font alive for as long as its GPU resources are: the map is
    // keyed by Font*, and a destroyed font's address could otherwise be
    // reused by a new font. Fonts created through Font::load/loadFromMemory
    // are shared-owned; anything else (exotic) just stays unmanaged.
    try {
        fontKeepAlive.push_back(font->shared_from_this());
    } catch (const std::bad_weak_ptr&) {
        // Not shared-owned: the owner must keep it alive (documented).
    }

    fonts.emplace(font, gpu);
    return &fonts.at(font);
}

// -- Run management (UI-3) --------------------------------------------------------------

void UIRenderer::Impl::appendQuadRun(std::array<UIVertex, 6> quad, const glm::vec4& shape,
                                     const glm::vec4& border, const bool ringOnly) {
    const uint32_t start = static_cast<uint32_t>(quads.size());
    quads.insert(quads.end(), quad.begin(), quad.end());

    if (!quadRuns.empty()) {
        QuadRun& run = quadRuns.back();
        if (run.shape == shape && run.border == border &&
            run.ringOnly == (ringOnly ? 1u : 0u)) {
            run.count += 6;
            return;
        }
    }
    quadRuns.push_back({start, 6, shape, border, ringOnly ? 1u : 0u, runSeq_++});
}

void UIRenderer::Impl::appendTextureQuad(std::string_view assetPath,
                                         std::array<UIVertex, 6> quad) {
    const uint32_t start = static_cast<uint32_t>(texQuads.size());
    texQuads.insert(texQuads.end(), quad.begin(), quad.end());

    if (!texRuns.empty() && texRuns.back().texture == assetPath) {
        texRuns.back().count += 6;
        return;
    }
    texRuns.push_back({start, 6, std::string(assetPath), runSeq_++});
}

/// Lazily resolves a nine-slice texture: the facade's texture registry loads
/// + caches the asset by path (the same texture materials sample); we wrap
/// its view/sampler into one of our descriptor sets and remember the pixel
/// size (read from the file header — the registry does not track extents).
/// A missing/undecodable asset caches a zero size (panels fall back to the
/// SDF path) so a bad path warns once, not per frame.
glm::vec2 UIRenderer::Impl::ensureTexture(std::string_view assetPath) {
    Renderer::OffscreenViewInfo info{};
    if (renderer == nullptr || !renderer->getTextureView(assetPath, info) ||
        info.imageView == nullptr || info.sampler == nullptr)
        return {0.0f, 0.0f};

    const std::string key(assetPath);
    if (const auto found = textures.find(key); found != textures.end()) {
        if (found->second.generation == info.generation)
            return found->second.size;
        // The registry invalidated + reloaded the asset (hot swap): re-wrap.
        vkFreeDescriptorSets(device, descriptorPool, 1, &found->second.set);
        textures.erase(found);
    }

    // Texture pixel size from the file header (stb_image's info path — the
    // full decode happened inside the registry).
    const std::filesystem::path candidate(assetPath);
    const std::filesystem::path resolved = candidate.is_absolute() ||
                                                   fs::fileExists(fs::normalized(assetPath))
                                               ? candidate
                                               : fs::Paths::assetPath(fs::normalized(assetPath));
    int width = 0;
    int height = 0;
    int channels = 0;
    if (!stbi_info(resolved.string().c_str(), &width, &height, &channels)) {
        VLK_LOG_WARN("UIRenderer: nine-slice texture '{}' unreadable; panels fall back "
                     "to the SDF path",
                     resolved.string());
        textures.emplace(key, TextureGpu{{0.0f, 0.0f}, VK_NULL_HANDLE, info.generation});
        return {0.0f, 0.0f};
    }

    TextureGpu gpu{};
    gpu.size = {static_cast<float>(width), static_cast<float>(height)};
    gpu.generation = info.generation;
    gpu.set = allocateDescriptorSet();
    writeSamplerDescriptor(gpu.set, static_cast<VkImageView>(info.imageView),
                           static_cast<VkSampler>(info.sampler));
    textures.emplace(key, gpu);
    return gpu.size;
}

// -- Teardown ---------------------------------------------------------------------------

void UIRenderer::Impl::destroyGpuObjects() {
    if (device == VK_NULL_HANDLE)
        return;
    VLK_VK_CHECK(vkDeviceWaitIdle(device));

    for (VkPipeline pipelineHandle : retiredPipelines)
        vkDestroyPipeline(device, pipelineHandle, nullptr);
    retiredPipelines.clear();
    if (pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    if (descriptorPool != VK_NULL_HANDLE) {
        // Descriptor sets (white + per-font + per-UI-texture) die with the
        // pool.
        vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
        whiteSet = VK_NULL_HANDLE;
        textures.clear(); // the wrapped registry sets are gone with the pool
    }
    if (setLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        setLayout = VK_NULL_HANDLE;
    }

    if (whiteImage != VK_NULL_HANDLE) {
        vkDestroySampler(device, whiteSampler, nullptr);
        vkDestroyImageView(device, whiteView, nullptr);
        vmaDestroyImage(allocator, whiteImage, whiteAllocation);
        whiteImage = VK_NULL_HANDLE;
        whiteView = VK_NULL_HANDLE;
        whiteSampler = VK_NULL_HANDLE;
        whiteAllocation = VK_NULL_HANDLE;
    }

    for (auto& [font, gpu] : fonts) {
        vkDestroySampler(device, gpu.sampler, nullptr);
        vkDestroyImageView(device, gpu.view, nullptr);
        vmaDestroyImage(allocator, gpu.image, gpu.allocation);
    }
    fonts.clear();
    fontKeepAlive.clear();

    for (VertexBuffers& buffers : retiredVertices) {
        vmaDestroyBuffer(allocator, buffers.buffer, buffers.allocation);
    }
    retiredVertices.clear();
    if (vertices.buffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, vertices.buffer, vertices.allocation);
        vertices = {};
    }

    if (uploadPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device, uploadPool, nullptr);
        uploadPool = VK_NULL_HANDLE;
    }
    if (allocator != VK_NULL_HANDLE) {
        vmaDestroyAllocator(allocator);
        allocator = VK_NULL_HANDLE;
    }
}

// ---------------------------------------------------------------------------
// UIBatch convenience builders
// ---------------------------------------------------------------------------

void UIBatch::addRect(const UIRect& rect, const glm::vec4& color) {
    if (rect.width <= 0.0f || rect.height <= 0.0f)
        return;
    // The white texture's texel center: coverage 1, color passes through.
    const glm::vec2 uv{0.5f, 0.5f};
    const glm::vec2 tl{rect.x, rect.y};
    const glm::vec2 tr{rect.x + rect.width, rect.y};
    const glm::vec2 br{rect.x + rect.width, rect.y + rect.height};
    const glm::vec2 bl{rect.x, rect.y + rect.height};
    addQuad({UIVertex{tl, uv, color}, UIVertex{tr, uv, color}, UIVertex{br, uv, color},
             UIVertex{tl, uv, color}, UIVertex{br, uv, color}, UIVertex{bl, uv, color}});
}

void UIBatch::addSdfRect(const UIRect& rect, const glm::vec4& color, const glm::vec4& shape,
                         const glm::vec4& borderColor, const bool ringOnly) {
    if (rect.width <= 0.0f || rect.height <= 0.0f)
        return;
    // SDF quads repurpose the uv as the pixel position within the rect (the
    // fragment stage reconstructs the signed distance from it + the pushed
    // shape); the white texture is clamped-to-edge so any uv samples white.
    const glm::vec2 tlPos{rect.x, rect.y};
    const glm::vec2 trPos{rect.x + rect.width, rect.y};
    const glm::vec2 brPos{rect.x + rect.width, rect.y + rect.height};
    const glm::vec2 blPos{rect.x, rect.y + rect.height};
    const glm::vec2 tlUv{0.0f, 0.0f};
    const glm::vec2 trUv{rect.width, 0.0f};
    const glm::vec2 brUv{rect.width, rect.height};
    const glm::vec2 blUv{0.0f, rect.height};
    addSdfQuad({UIVertex{tlPos, tlUv, color}, UIVertex{trPos, trUv, color},
                UIVertex{brPos, brUv, color}, UIVertex{tlPos, tlUv, color},
                UIVertex{brPos, brUv, color}, UIVertex{blPos, blUv, color}},
               shape, borderColor, ringOnly);
}

void UIBatch::addText(Font& font, const std::string_view text, const glm::vec2 topLeft,
                      const glm::vec4& color, const float scale) {
    if (!font.valid())
        return;
    std::vector<UIVertex> vertices;
    font.appendTextQuads(text, topLeft, color, vertices, scale);
    if (!vertices.empty())
        addGlyphRun(font, vertices);
}

// ---------------------------------------------------------------------------
// UIRenderer
// ---------------------------------------------------------------------------

UIRenderer& UIRenderer::get() {
    static UIRenderer instance;
    return instance;
}

UIRenderer::~UIRenderer() {
    shutdown();
}

bool UIRenderer::init(Renderer& renderer) {
    if (impl_ != nullptr) {
        VLK_LOG_WARN("UIRenderer::init called on an already initialized UIRenderer");
        return true;
    }

    auto impl = std::make_unique<Impl>();

    Renderer::ImGuiBackendInfo info{};
    if (!renderer.getImGuiBackendInfo(info)) {
        VLK_LOG_ERROR("UIRenderer: init requires an initialized Renderer");
        return false;
    }
    impl->renderer = &renderer;
    impl->physicalDevice = static_cast<VkPhysicalDevice>(info.physicalDevice);
    impl->device = static_cast<VkDevice>(info.device);
    impl->graphicsQueue = static_cast<VkQueue>(info.queue);
    impl->graphicsFamily = *static_cast<const uint32_t*>(info.queueFamily);
    impl->renderPass = static_cast<VkRenderPass>(info.renderPass);
    impl->runtimeGeneration = info.runtimeGeneration;

    // Own VMA allocator wired to the same volk dispatch tables as the
    // renderer's (the facade's allocator is not part of the handshake).
    VmaAllocatorCreateInfo allocatorInfo{};
    allocatorInfo.physicalDevice = impl->physicalDevice;
    allocatorInfo.device = impl->device;
    allocatorInfo.instance = static_cast<VkInstance>(info.instance);
    allocatorInfo.vulkanApiVersion = info.apiVersion;
    VmaVulkanFunctions vulkanFunctions{};
    VLK_VK_CHECK(vmaImportVulkanFunctionsFromVolk(&allocatorInfo, &vulkanFunctions));
    allocatorInfo.pVulkanFunctions = &vulkanFunctions;
    VLK_VK_CHECK(vmaCreateAllocator(&allocatorInfo, &impl->allocator));

    // Command pool for the one-off atlas uploads.
    VkCommandPoolCreateInfo uploadPoolInfo{};
    uploadPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    uploadPoolInfo.queueFamilyIndex = impl->graphicsFamily;
    VLK_VK_CHECK(vkCreateCommandPool(impl->device, &uploadPoolInfo, nullptr,
                                     &impl->uploadPool));

    // Sampler set layout (binding 0: combined image sampler, fragment stage).
    VkDescriptorSetLayoutBinding samplerBinding{};
    samplerBinding.binding = 0;
    samplerBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    samplerBinding.descriptorCount = 1;
    samplerBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
    setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setLayoutInfo.bindingCount = 1;
    setLayoutInfo.pBindings = &samplerBinding;
    VLK_VK_CHECK(vkCreateDescriptorSetLayout(impl->device, &setLayoutInfo, nullptr,
                                             &impl->setLayout));

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = kMaxDescriptorSets;

    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets = kMaxDescriptorSets;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VLK_VK_CHECK(vkCreateDescriptorPool(impl->device, &poolInfo, nullptr,
                                        &impl->descriptorPool));

    // Pipeline layout: the sampler set + the push constants (ortho for the
    // vertex stage; SDF shape/border/texture-mode state for the fragment).
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(UiPushConstants);

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &impl->setLayout;
    VLK_VK_CHECK(vkCreatePipelineLayout(impl->device, &pipelineLayoutInfo, nullptr,
                                        &impl->pipelineLayout));

    if (!impl->createWhiteTexture()) {
        VLK_LOG_ERROR("UIRenderer: white fallback texture failed to upload");
        return false;
    }

    if (!impl->createPipeline(impl->renderPass)) {
        VLK_LOG_ERROR("UIRenderer: pipeline creation failed; UI rendering stays disabled");
        return false;
    }

    // Ring vertex buffer (initial 1 MiB per frame slice).
    impl->ensureVertexCapacity(0);

    impl_ = impl.release();
    VLK_LOG_INFO("UIRenderer initialized ({} frame slice(s), {:.1f} KiB vertex ring)",
                 Impl::kFrameSlices,
                 static_cast<double>(kInitialVertexCapacity * Impl::kFrameSlices) / 1024.0);
    return true;
}

void UIRenderer::shutdown() {
    if (impl_ == nullptr)
        return;
    VLK_LOG_INFO("UIRenderer shut down");
    delete impl_;
    impl_ = nullptr;
}

// -- Theming (UI-2) ------------------------------------------------------------

void UIRenderer::setTheme(Theme theme) {
    theme_ = std::move(theme);
    themeHintConsumed_ = false; // re-arm scene hints after an explicit switch
}

bool UIRenderer::loadTheme(const std::filesystem::path& path) {
    const std::filesystem::path resolved =
        path.is_absolute() ? path : fs::Paths::assetPath(fs::normalized(path.string()));
    if (!fs::fileExists(resolved.string())) {
        VLK_LOG_WARN("UIRenderer: theme file '{}' not found (theme unchanged)",
                     resolved.string());
        return false;
    }
    theme_ = Theme::loadOrDefault(resolved);
    themeHintConsumed_ = false; // explicit load: re-arm scene hints
    VLK_LOG_INFO("UIRenderer: theme '{}' loaded from '{}'", theme_.name, resolved.string());
    return true;
}

void UIRenderer::applyThemeHint(const std::filesystem::path& path) {
    // First-loaded-wins: the first hint since the last explicit setTheme/
    // loadTheme applies; later hints (e.g. nested panels) in the same scene
    // load are ignored. The hint is consumed even when its file is missing
    // (the FIRST hint's intent wins) — note loadTheme() re-arms hints, so
    // consumption is marked after the load.
    if (themeHintConsumed_)
        return;
    loadTheme(path);
    themeHintConsumed_ = true;
}

void UIRenderer::updateThemeWatch() {
    if (!themeWatchArmed_) {
        // Arming is one-shot: read the env var once, remember the watched
        // file's current write time (its initial content does NOT load —
        // the scene's own hint already established the starting theme).
        const char* spec = std::getenv("VLK_UI_THEME_WATCH");
        if (spec == nullptr || *spec == '\0')
            return;
        themeWatchArmed_ = true;
        themeWatchPath_ = spec;
        std::error_code ec;
        themeWatchModified_ = std::filesystem::last_write_time(themeWatchPath_, ec);
        if (ec)
            themeWatchModified_ = std::filesystem::file_time_type::min();
        VLK_LOG_INFO("UIRenderer: VLK_UI_THEME_WATCH armed on '{}' (write an asset-relative "
                     "theme path into it to switch themes live)",
                     themeWatchPath_.string());
        return;
    }

    std::error_code ec;
    const auto modified = std::filesystem::last_write_time(themeWatchPath_, ec);
    if (ec || modified == themeWatchModified_)
        return;
    themeWatchModified_ = modified;

    std::string content;
    if (!fs::readFileText(themeWatchPath_.string(), content))
        return;
    // First line only, whitespace-trimmed.
    const size_t begin = content.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos)
        return;
    const size_t end = content.find_last_not_of(" \t\r\n");
    const std::string themePath = content.substr(begin, end - begin + 1);
    if (loadTheme(themePath))
        VLK_LOG_INFO("UIRenderer: theme switched to '{}' (VLK_UI_THEME_WATCH)", themePath);
}

// -- Frame build --------------------------------------------------------------------

void UIRenderer::buildFrame(Node& widgetRoot, const glm::vec2 framebufferSize) {
    if (impl_ == nullptr)
        return;
    Impl& impl = *impl_;

    // Debug hook: a live theme switch must land BEFORE this frame's widgets
    // resolve their styles (no-op unless VLK_UI_THEME_WATCH is set).
    updateThemeWatch();

    // A fresh build invalidates whatever the previous batch held.
    impl.pendingFrame = false;
    impl.quads.clear();
    impl.glyphs.clear();
    impl.runs.clear();
    impl.quadRuns.clear();
    impl.texQuads.clear();
    impl.texRuns.clear();
    impl.runSeq_ = 0;

    // Top-left origin ortho: glm::ortho maps the BOTTOM edge to NDC -1, so
    // with bottom=0/top=h, UI y=0 lands at NDC -1 — the top of a Vulkan
    // viewport — and UI coordinates map 1:1 to framebuffer pixels. Vertex
    // z=0 maps inside the clip range (near=0/far=1 under
    // GLM_FORCE_DEPTH_ZERO_TO_ONE).
    impl.ortho = glm::ortho(0.0f, framebufferSize.x, 0.0f, framebufferSize.y, 0.0f, 1.0f);

    Impl::FrameBatch batch{impl};
    WidgetNode::paintWidgets(widgetRoot, framebufferSize, batch);

    const size_t totalVertices = impl.quads.size() + impl.glyphs.size() + impl.texQuads.size();
    if (totalVertices == 0)
        return;

    // Make sure every run's atlas is uploaded BEFORE recording (uploads
    // submit work; they must not happen inside an open render pass).
    for (const Impl::GlyphRun& run : impl.runs)
        impl.ensureFontGpu(run.font);

    const VkDeviceSize neededBytes =
        static_cast<VkDeviceSize>(totalVertices) * sizeof(UIVertex);
    impl.ensureVertexCapacity(neededBytes);
    impl.pendingFrame = true;

    // Write this frame's batch into the ring slice record() will draw: quads
    // first, then glyph runs, then texture quads (record() draws them by run
    // sequence, so the memory layout does not affect z-ordering).
    const VkDeviceSize sliceOffset =
        static_cast<VkDeviceSize>(impl.sliceCursor) * impl.vertices.capacityPerFrame;
    auto* vertexDst =
        reinterpret_cast<UIVertex*>(static_cast<std::byte*>(impl.vertices.mapped) + sliceOffset);
    if (!impl.quads.empty())
        std::memcpy(vertexDst, impl.quads.data(), impl.quads.size() * sizeof(UIVertex));
    if (!impl.glyphs.empty())
        std::memcpy(vertexDst + impl.quads.size(), impl.glyphs.data(),
                    impl.glyphs.size() * sizeof(UIVertex));
    if (!impl.texQuads.empty())
        std::memcpy(vertexDst + impl.quads.size() + impl.glyphs.size(), impl.texQuads.data(),
                    impl.texQuads.size() * sizeof(UIVertex));

    const VkDeviceSize flushSize = std::min(alignCapacity(neededBytes),
                                            impl.vertices.capacityPerFrame);
    VLK_VK_CHECK(vmaFlushAllocation(impl.allocator, impl.vertices.allocation, sliceOffset,
                                    flushSize));
}

// -- Record ------------------------------------------------------------------------

void UIRenderer::record(void* commandBufferNative) {
    if (impl_ == nullptr)
        return;
    Impl& impl = *impl_;

    // One record consumes the most recent build's batch; without a build
    // there is nothing safe to draw.
    if (!impl.pendingFrame)
        return;
    impl.pendingFrame = false;

    const auto commandBuffer = static_cast<VkCommandBuffer>(commandBufferNative);
    if (commandBuffer == VK_NULL_HANDLE)
        return;

    const uint32_t quadVertices = static_cast<uint32_t>(impl.quads.size());
    const uint32_t glyphVertices = static_cast<uint32_t>(impl.glyphs.size());
    const uint32_t texVertices = static_cast<uint32_t>(impl.texQuads.size());
    if (quadVertices + glyphVertices + texVertices == 0)
        return;

    // The final pass may have been rebuilt since the pipeline was made.
    impl.refreshPipelineRuntime();
    if (impl.pipeline == VK_NULL_HANDLE)
        return;

    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl.pipeline);

    const VkBuffer vertexBuffer = impl.vertices.buffer;
    const VkDeviceSize sliceOffset =
        static_cast<VkDeviceSize>(impl.sliceCursor) * impl.vertices.capacityPerFrame;
    vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &sliceOffset);

    const uint32_t glyphOffset = quadVertices;
    const uint32_t texOffset = quadVertices + glyphVertices;

    // Draw kinds interleave in APPEND order (run seq) so tree-order painting
    // z-layers correctly across quads, text, and nine-slice textures.
    struct DrawSlice {
        uint64_t seq;
        int kind; // 0 = quad run, 1 = glyph run, 2 = texture run
        uint32_t index;
    };
    std::vector<DrawSlice> slices;
    slices.reserve(impl.quadRuns.size() + impl.runs.size() + impl.texRuns.size());
    for (uint32_t i = 0; i < impl.quadRuns.size(); ++i)
        slices.push_back({impl.quadRuns[i].seq, 0, i});
    for (uint32_t i = 0; i < impl.runs.size(); ++i)
        slices.push_back({impl.runs[i].seq, 1, i});
    for (uint32_t i = 0; i < impl.texRuns.size(); ++i)
        slices.push_back({impl.texRuns[i].seq, 2, i});
    std::sort(slices.begin(), slices.end(),
              [](const DrawSlice& a, const DrawSlice& b) { return a.seq < b.seq; });

    const auto push = [&](const glm::vec4& shape, const glm::vec4& border,
                          const glm::vec2 flags) {
        const UiPushConstants constants{impl.ortho, shape, border, {flags.x, flags.y, 0.0f, 0.0f}};
        vkCmdPushConstants(commandBuffer, impl.pipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(UiPushConstants), &constants);
    };

    for (const DrawSlice& slice : slices) {
        switch (slice.kind) {
        case 0: {
            const Impl::QuadRun& run = impl.quadRuns[slice.index];
            push(run.shape, run.border, {0.0f, run.ringOnly != 0 ? 1.0f : 0.0f});
            vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    impl.pipelineLayout, 0, 1, &impl.whiteSet, 0, nullptr);
            vkCmdDraw(commandBuffer, run.count, 1, run.start, 0);
            break;
        }
        case 1: {
            const Impl::GlyphRun& run = impl.runs[slice.index];
            if (const auto found = impl.fonts.find(run.font); found != impl.fonts.end()) {
                push(glm::vec4(0.0f), glm::vec4(0.0f), {0.0f, 0.0f}); // .r coverage
                vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        impl.pipelineLayout, 0, 1, &found->second.set, 0,
                                        nullptr);
                vkCmdDraw(commandBuffer, run.count, 1, glyphOffset + run.start, 0);
            }
            break;
        }
        case 2: {
            const Impl::TextureRun& run = impl.texRuns[slice.index];
            if (const auto found = impl.textures.find(run.texture);
                found != impl.textures.end() && found->second.set != VK_NULL_HANDLE) {
                push(glm::vec4(0.0f), glm::vec4(0.0f), {1.0f, 0.0f}); // RGBA texture
                vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        impl.pipelineLayout, 0, 1, &found->second.set, 0,
                                        nullptr);
                vkCmdDraw(commandBuffer, run.count, 1, texOffset + run.start, 0);
            }
            break;
        }
        default:
            break;
        }
    }

    // Ring discipline: this slice's data was consumed; the next buildFrame
    // writes the next slice (the renderer's fence for that frame index
    // signals before beginFrame hands out the matching command buffer).
    impl.sliceCursor = (impl.sliceCursor + 1) % Impl::kFrameSlices;
}

// -- Shared font ---------------------------------------------------------------------

std::shared_ptr<Font> UIRenderer::defaultFont() {
    if (impl_ == nullptr)
        return nullptr;
    impl_->defaultFont(); // lazy bake
    return impl_->defaultFont_;
}

} // namespace vlk
