#include "ResourceRegistry.hpp"

#include "PassGraph.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Render/Camera.hpp"

// Single TU defining the stb_image implementation for the whole engine: all
// texture decode paths (file, memory) go through the resource registry (the
// old Renderer.cpp carried it before the phase-2 split) so other TUs must
// not define STB_IMAGE_IMPLEMENTATION.
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <utility>

namespace vlk {
namespace render {

namespace {

/// Accepts absolute paths and cwd-relative paths as-is; anything else
/// resolves against the asset base.
std::filesystem::path resolveTexturePath(std::string_view path) {
    const std::filesystem::path candidate(path);
    if (candidate.is_absolute() || fs::fileExists(fs::normalized(path)))
        return candidate;
    return fs::Paths::assetPath(path);
}

} // namespace

// -- Camera UBO ----------------------------------------------------------------

/// One persistently mapped UBO with a slice per (view, frame in flight); the
/// facade's beginFrame() rewrites the active slices from the per-view bound
/// cameras and flushes them for the GPU.
void ResourceRegistry::createCameraUbo(const RenderDevice& context) {
    VLK_VERIFY(cameraUboBuffer == VK_NULL_HANDLE, "Camera UBO already created");

    const VkDeviceSize size = static_cast<VkDeviceSize>(sizeof(CameraUbo)) *
                              MAX_FRAMES_IN_FLIGHT * kViewCount;
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                           VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo allocationResult{};
    VLK_VK_CHECK(vmaCreateBuffer(context.allocator, &bufferInfo, &allocationInfo,
                                 &cameraUboBuffer, &cameraUboAllocation, &allocationResult));
    cameraUboMapped = allocationResult.pMappedData;
}

void ResourceRegistry::destroyCameraUbo(const RenderDevice& context) {
    if (cameraUboBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(context.allocator, cameraUboBuffer, cameraUboAllocation);
        cameraUboBuffer = VK_NULL_HANDLE;
        cameraUboAllocation = VK_NULL_HANDLE;
        cameraUboMapped = nullptr;
    }
}

void ResourceRegistry::updateCameraUbo(const RenderDevice& context,
                                       const std::array<VkExtent2D, kViewCount>& extents,
                                       uint32_t frameIndex) {
    for (uint32_t view = 0; view < kViewCount; ++view) {
        CameraUbo data{};
        if (cameraNodes_[view] != nullptr) {
            data.view = cameraNodes_[view]->view();
            const VkExtent2D extent = extents[view];
            const float aspect = extent.height > 0
                ? static_cast<float>(extent.width) / static_cast<float>(extent.height)
                : 1.0f;
            data.proj = cameraNodes_[view]->projection(aspect);
        } else {
            data.view = glm::mat4(1.0f);
            data.proj = glm::mat4(1.0f);
            if (!warnedNoCamera_[view]) {
                // Only warn for the views a scene pass actually renders; an
                // unbound editor view without an editor pass is not an error.
                if (view == kGameView || cameraNodes_[kGameView] != cameraNodes_[kEditorView])
                    VLK_LOG_WARN("Renderer: no camera set for the {} view ({}); meshes draw "
                                 "with an identity view/projection",
                                 view == kGameView ? "game" : "editor",
                                 view == kGameView ? "setCamera" : "setEditorCamera");
                warnedNoCamera_[view] = true;
            }
        }

        const VkDeviceSize offset = static_cast<VkDeviceSize>(view * MAX_FRAMES_IN_FLIGHT +
                                                              frameIndex) * sizeof(CameraUbo);
        std::memcpy(static_cast<std::uint8_t*>(cameraUboMapped) + offset, &data,
                    sizeof(CameraUbo));
        vmaFlushAllocation(context.allocator, cameraUboAllocation, offset, sizeof(CameraUbo));
    }
}

// -- Lifecycle ------------------------------------------------------------------

/// Material descriptor infra: set layout (binding 0: albedo combined image
/// sampler, binding 1: params UBO), a pool, the params ring buffer for the
/// legacy tint overload, the 1x1 white fallback texture and the default
/// material set. Runs before any pipeline is built (the mesh pipeline layout
/// references the set layout) and survives pipeline rebuilds.
void ResourceRegistry::createMaterialRuntime(const RenderDevice& context, UploadPool& uploads) {
    VLK_VERIFY(materialSetLayout == VK_NULL_HANDLE, "Material runtime already created");

    VkPhysicalDeviceProperties deviceProperties{};
    vkGetPhysicalDeviceProperties(context.physicalDevice, &deviceProperties);
    materialUboAlignment = deviceProperties.limits.minUniformBufferOffsetAlignment;
    if (materialUboAlignment == 0)
        materialUboAlignment = 1;
    materialRingStride = (static_cast<VkDeviceSize>(sizeof(MaterialParams)) +
                          materialUboAlignment - 1) /
                         materialUboAlignment * materialUboAlignment;

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 2;
    layoutInfo.pBindings = bindings;
    VLK_VK_CHECK(vkCreateDescriptorSetLayout(context.device, &layoutInfo, nullptr,
                                             &materialSetLayout));

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[0].descriptorCount = 1024;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    poolSizes[1].descriptorCount = 1024;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets = 1024;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VLK_VK_CHECK(vkCreateDescriptorPool(context.device, &poolInfo, nullptr,
                                        &materialDescriptorPool));

    // Params ring buffer (host-visible, persistently mapped).
    const VkDeviceSize ringSize = materialRingStride * kMaterialRingSlices;
    VkBufferCreateInfo ringBufferInfo{};
    ringBufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    ringBufferInfo.size = ringSize;
    ringBufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    VmaAllocationCreateInfo ringAllocationInfo{};
    ringAllocationInfo.usage = VMA_MEMORY_USAGE_AUTO;
    ringAllocationInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                               VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo ringAllocationResult{};
    VLK_VK_CHECK(vmaCreateBuffer(context.allocator, &ringBufferInfo, &ringAllocationInfo,
                                 &materialRingBuffer, &materialRingAllocation,
                                 &ringAllocationResult));
    materialRingMapped = ringAllocationResult.pMappedData;

    // 1x1 white fallback texture (first registered texture).
    static const uint8_t whitePixel[4] = {255, 255, 255, 255};
    defaultWhiteTextureId = createTexture(context, uploads, 1, 1, whitePixel);
    VLK_VERIFY(defaultWhiteTextureId != 0, "White fallback texture failed to upload");

    // Default material set: white texture + the params ring (dynamic UBO).
    VkDescriptorSetAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateInfo.descriptorPool = materialDescriptorPool;
    allocateInfo.descriptorSetCount = 1;
    allocateInfo.pSetLayouts = &materialSetLayout;
    VLK_VK_CHECK(vkAllocateDescriptorSets(context.device, &allocateInfo, &defaultMaterialSet));

    const TextureResources& whiteTexture = textures[defaultWhiteTextureId];
    VkDescriptorImageInfo imageInfo{};
    imageInfo.sampler = whiteTexture.sampler;
    imageInfo.imageView = whiteTexture.view;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = materialRingBuffer;
    bufferInfo.offset = 0;
    bufferInfo.range = sizeof(MaterialParams);

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = defaultMaterialSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &imageInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = defaultMaterialSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[1].pBufferInfo = &bufferInfo;
    vkUpdateDescriptorSets(context.device, 2, writes, 0, nullptr);

    VLK_LOG_INFO("Material runtime created (params stride {} B, ring slices {})",
                 static_cast<uint32_t>(materialRingStride), kMaterialRingSlices);
}

void ResourceRegistry::destroyMaterialRuntime(const RenderDevice& context) {
    if (context.device == VK_NULL_HANDLE)
        return;
    // Free each material's set + params buffer (sets die with the pool too,
    // but explicit frees keep the pool reusable across material churn).
    for (auto& [id, material] : materials) {
        if (material.set != VK_NULL_HANDLE)
            vkFreeDescriptorSets(context.device, materialDescriptorPool, 1, &material.set);
        if (material.paramsBuffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(context.allocator, material.paramsBuffer,
                             material.paramsAllocation);
    }
    materials.clear();
    nextMaterialId = 1;
    defaultMaterialSet = VK_NULL_HANDLE;

    if (materialRingBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(context.allocator, materialRingBuffer, materialRingAllocation);
        materialRingBuffer = VK_NULL_HANDLE;
        materialRingAllocation = VK_NULL_HANDLE;
        materialRingMapped = nullptr;
        materialRingCursor = 0;
    }
    if (materialDescriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(context.device, materialDescriptorPool, nullptr);
        materialDescriptorPool = VK_NULL_HANDLE;
    }
    if (materialSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(context.device, materialSetLayout, nullptr);
        materialSetLayout = VK_NULL_HANDLE;
    }
}

void ResourceRegistry::destroyAllTextures(const RenderDevice& context) {
    if (textures.empty())
        return;
    if (context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(context.device));
    for (auto& [id, texture] : textures) {
        if (texture.sampler != VK_NULL_HANDLE)
            vkDestroySampler(context.device, texture.sampler, nullptr);
        if (texture.view != VK_NULL_HANDLE)
            vkDestroyImageView(context.device, texture.view, nullptr);
        vmaDestroyImage(context.allocator, texture.image, texture.allocation);
    }
    textures.clear();
    texturePathCache.clear();
    nextTextureId = 1;
    defaultWhiteTextureId = 0;
}

/// Frees every registered mesh. Must run with the device idle (shutdown path;
/// GpuMesh::destroy waits first on its own).
void ResourceRegistry::destroyAllMeshes(const RenderDevice& context) {
    if (meshes.empty())
        return;
    if (context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(context.device));
    for (auto& [id, meshBuffers] : meshes) {
        vmaDestroyBuffer(context.allocator, meshBuffers.vertexBuffer, meshBuffers.vertexAllocation);
        vmaDestroyBuffer(context.allocator, meshBuffers.indexBuffer, meshBuffers.indexAllocation);
    }
    meshes.clear();
    nextMeshId = 1;
}

// -- Meshes ------------------------------------------------------------------------

uint32_t ResourceRegistry::createMesh(const RenderDevice& context, UploadPool& uploads,
                                      const MeshData& data) {
    VmaAllocator allocator = context.allocator;

    const VkDeviceSize vertexSize = static_cast<VkDeviceSize>(sizeof(Vertex)) * data.vertices.size();
    const VkDeviceSize indexSize = static_cast<VkDeviceSize>(sizeof(uint32_t)) * data.indices.size();

    // 1. Staging copies (host-visible, persistently mapped) + device-local
    //    targets created once and drawn from for the mesh's lifetime.
    UploadPool::StagingBuffer stagingVertex = uploads.createStaging(context, vertexSize);
    UploadPool::StagingBuffer stagingIndex = uploads.createStaging(context, indexSize);

    VmaAllocation vertexAllocation = VK_NULL_HANDLE;
    VmaAllocation indexAllocation = VK_NULL_HANDLE;
    VkBuffer vertexBuffer = createVmaBuffer(
        allocator, vertexSize,
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0,
        VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, vertexAllocation, nullptr);
    VkBuffer indexBuffer = createVmaBuffer(
        allocator, indexSize,
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0,
        VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, indexAllocation, nullptr);

    std::memcpy(stagingVertex.mapped, data.vertices.data(), static_cast<size_t>(vertexSize));
    std::memcpy(stagingIndex.mapped, data.indices.data(), static_cast<size_t>(indexSize));
    VLK_VK_CHECK(vmaFlushAllocation(allocator, stagingVertex.allocation, 0, vertexSize));
    VLK_VK_CHECK(vmaFlushAllocation(allocator, stagingIndex.allocation, 0, indexSize));

    // 2. One-off copy submission on the graphics queue, fenced wait.
    uploads.submitImmediate(context, [&](VkCommandBuffer uploadCommandBuffer) {
        VkBufferCopy vertexCopy{0, 0, vertexSize};
        vkCmdCopyBuffer(uploadCommandBuffer, stagingVertex.buffer, vertexBuffer, 1, &vertexCopy);
        VkBufferCopy indexCopy{0, 0, indexSize};
        vkCmdCopyBuffer(uploadCommandBuffer, stagingIndex.buffer, indexBuffer, 1, &indexCopy);
    });

    // 3. Cleanup: staging buffers go away (the fence + command buffer were
    //    released by the submit helper).
    uploads.destroyStaging(context, stagingVertex);
    uploads.destroyStaging(context, stagingIndex);

    const uint32_t meshId = nextMeshId++;
    MeshBuffers& meshBuffers = meshes[meshId];
    meshBuffers.vertexBuffer = vertexBuffer;
    meshBuffers.vertexAllocation = vertexAllocation;
    meshBuffers.indexBuffer = indexBuffer;
    meshBuffers.indexAllocation = indexAllocation;
    meshBuffers.indexCount = static_cast<uint32_t>(data.indices.size());

    VLK_LOG_INFO("Mesh uploaded ({} vertices, {} indices)", data.vertices.size(),
                 data.indices.size());
    return meshId;
}

void ResourceRegistry::destroyMesh(const RenderDevice& context, uint32_t meshId) {
    const auto found = meshes.find(meshId);
    if (found == meshes.end())
        return;

    // The buffers may still be referenced by the last submitted frame; go
    // through the device idle before freeing (meshes are destroyed rarely).
    if (context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(context.device));

    vmaDestroyBuffer(context.allocator, found->second.vertexBuffer,
                     found->second.vertexAllocation);
    vmaDestroyBuffer(context.allocator, found->second.indexBuffer,
                     found->second.indexAllocation);
    meshes.erase(found);
}

const MeshBuffers* ResourceRegistry::findMesh(uint32_t meshId) const {
    const auto found = meshes.find(meshId);
    return found != meshes.end() ? &found->second : nullptr;
}

const CachedMeshAsset* ResourceRegistry::findCachedMeshAsset(const std::string& key) const {
    const auto found = meshPathCache.find(key);
    return found != meshPathCache.end() ? &found->second : nullptr;
}

void ResourceRegistry::cacheMeshAsset(const std::string& key, const CachedMeshAsset& asset) {
    meshPathCache[key] = asset;
}

// -- Textures ------------------------------------------------------------------------

/// Uploads RGBA8 pixels as an R8G8B8A8_SRGB device-local image (staging copy
/// -> one-off fenced submission, same pattern as mesh uploads), plus a view
/// and a linear wrap sampler. Single mip level (no mip chain yet).
uint32_t ResourceRegistry::createTexture(const RenderDevice& context, UploadPool& uploads,
                                         uint32_t width, uint32_t height, const uint8_t* rgba) {
    VLK_VERIFY(width > 0 && height > 0, "Texture size must be non-empty");
    VLK_VERIFY(rgba != nullptr, "Texture pixels must not be null");

    const VkDeviceSize byteCount =
        static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height) * 4;

    // 1. Staging copy (host-visible, persistently mapped).
    UploadPool::StagingBuffer staging = uploads.createStaging(context, byteCount);
    std::memcpy(staging.mapped, rgba, static_cast<size_t>(byteCount));
    VLK_VK_CHECK(vmaFlushAllocation(context.allocator, staging.allocation, 0, byteCount));

    // 2. Device-local image.
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R8G8B8A8_SRGB;
    imageInfo.extent = VkExtent3D{width, height, 1};
    imageInfo.mipLevels = 1; // no mip chain yet (single level)
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocationInfo{};
    allocationInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VLK_VK_CHECK(vmaCreateImage(context.allocator, &imageInfo, &allocationInfo, &image,
                                &allocation, nullptr));

    // 3. One-off copy submission: UNDEFINED -> TRANSFER_DST -> SHADER_READ_ONLY.
    uploads.submitImmediate(context, [&](VkCommandBuffer uploadCommandBuffer) {
        VkImageMemoryBarrier toTransfer{};
        toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = image;
        toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toTransfer.srcAccessMask = 0;
        toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(uploadCommandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &toTransfer);

        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = VkExtent3D{width, height, 1};
        vkCmdCopyBufferToImage(uploadCommandBuffer, staging.buffer, image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

        VkImageMemoryBarrier toShaderRead{};
        toShaderRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toShaderRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShaderRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toShaderRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShaderRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toShaderRead.image = image;
        toShaderRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toShaderRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toShaderRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(uploadCommandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &toShaderRead);
    });

    // 4. Cleanup + view + sampler (the fence + command buffer were released
    //    by the submit helper).
    uploads.destroyStaging(context, staging);

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R8G8B8A8_SRGB;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateImageView(context.device, &viewInfo, nullptr, &view));

    VkFormatProperties formatProperties{};
    vkGetPhysicalDeviceFormatProperties(context.physicalDevice, VK_FORMAT_R8G8B8A8_SRGB,
                                        &formatProperties);
    const bool linearFilterable =
        (formatProperties.optimalTilingFeatures &
         VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    const VkFilter filter = linearFilterable ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = filter;
    samplerInfo.minFilter = filter;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 0.0f; // single mip level
    VkSampler sampler = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkCreateSampler(context.device, &samplerInfo, nullptr, &sampler));

    const uint32_t textureId = nextTextureId++;
    TextureResources& resources = textures[textureId];
    resources.image = image;
    resources.allocation = allocation;
    resources.view = view;
    resources.sampler = sampler;

    VLK_LOG_INFO("Texture uploaded ({}x{}, sRGB RGBA8)", width, height);
    return textureId;
}

/// Decodes an image file via stb_image (forced RGBA) and uploads it.
uint32_t ResourceRegistry::loadTextureAsset(const RenderDevice& context, UploadPool& uploads,
                                            std::string_view path) {
    const std::filesystem::path resolved = resolveTexturePath(path);
    const std::string pathText = resolved.string();

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load(pathText.c_str(), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        VLK_LOG_ERROR("Renderer: texture decode failed for '{}': {}", pathText,
                      stbi_failure_reason() ? stbi_failure_reason() : "unknown error");
        return 0;
    }

    const uint32_t textureId = createTexture(context, uploads, static_cast<uint32_t>(width),
                                             static_cast<uint32_t>(height), pixels);
    stbi_image_free(pixels);
    return textureId;
}

/// Decodes an in-memory image via stb_image (forced RGBA) and uploads it.
uint32_t ResourceRegistry::loadTextureMemory(const RenderDevice& context, UploadPool& uploads,
                                             const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0) {
        VLK_LOG_ERROR("Renderer::createTextureFromMemory: empty image data");
        return 0;
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(data, static_cast<int>(size), &width, &height,
                                            &channels, 4);
    if (pixels == nullptr) {
        VLK_LOG_ERROR("Renderer: texture decode failed for in-memory image ({} bytes): {}",
                      size, stbi_failure_reason() ? stbi_failure_reason() : "unknown error");
        return 0;
    }

    const uint32_t textureId = createTexture(context, uploads, static_cast<uint32_t>(width),
                                             static_cast<uint32_t>(height), pixels);
    stbi_image_free(pixels);
    return textureId;
}

void ResourceRegistry::destroyTexture(const RenderDevice& context, uint32_t textureId) {
    const auto found = textures.find(textureId);
    if (found == textures.end())
        return;

    // The image may still be sampled by the last submitted frame; go through
    // the device idle before freeing (textures are destroyed rarely).
    if (context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(context.device));

    if (found->second.sampler != VK_NULL_HANDLE)
        vkDestroySampler(context.device, found->second.sampler, nullptr);
    if (found->second.view != VK_NULL_HANDLE)
        vkDestroyImageView(context.device, found->second.view, nullptr);
    vmaDestroyImage(context.allocator, found->second.image, found->second.allocation);
    textures.erase(found);
}

// -- Materials ----------------------------------------------------------------------

/// Resolves a material's texture path to a texture id ("" -> white
/// fallback; unknown paths load once and cache by normalized path;
/// failures fall back to white and are retried on the next create).
uint32_t ResourceRegistry::resolveTextureForMaterial(const RenderDevice& context,
                                                     UploadPool& uploads,
                                                     const std::string& texturePath) {
    if (texturePath.empty() || defaultWhiteTextureId == 0)
        return defaultWhiteTextureId;
    const std::string key = fs::normalized(texturePath);
    if (auto found = texturePathCache.find(key); found != texturePathCache.end())
        return found->second;

    const uint32_t textureId = loadTextureAsset(context, uploads, texturePath);
    if (textureId != 0) {
        texturePathCache[key] = textureId;
        return textureId;
    }
    VLK_LOG_WARN("Renderer: material texture '{}' could not be loaded; binding the white "
                 "fallback instead",
                 texturePath);
    return defaultWhiteTextureId;
}

/// Writes one MaterialParams slice into the ring (legacy tint overload) and
/// returns the slice index for the bind's dynamic offset.
uint32_t ResourceRegistry::writeTintSlice(const RenderDevice& context, const glm::vec4& tint) {
    const uint32_t slice = materialRingCursor++ % kMaterialRingSlices;
    const auto offset = static_cast<VkDeviceSize>(slice) * materialRingStride;
    const MaterialParams params{tint, 48.0f}; // matches the pre-A3 shader constant
    std::memcpy(static_cast<std::uint8_t*>(materialRingMapped) + offset, &params,
                sizeof(MaterialParams));
    vmaFlushAllocation(context.allocator, materialRingAllocation, offset,
                       sizeof(MaterialParams));
    return slice;
}

uint32_t ResourceRegistry::createMaterial(const RenderDevice& context, UploadPool& uploads,
                                          const MaterialData& data) {
    // Texture resolution: explicit asset path (loaded + cached by path) wins
    // over a pre-uploaded texture handle; neither -> white fallback. Handles
    // that don't exist in the registry are ignored (already destroyed).
    uint32_t textureId = defaultWhiteTextureId;
    if (!data.texturePath.empty()) {
        textureId = resolveTextureForMaterial(context, uploads, data.texturePath);
    } else if (data.textureId != 0 && textures.contains(data.textureId)) {
        textureId = data.textureId;
    }
    const auto textureFound = textures.find(textureId);
    if (textureFound == textures.end()) {
        VLK_LOG_ERROR("Renderer::createMaterial: material texture {} is missing", textureId);
        return 0;
    }
    const TextureResources& texture = textureFound->second;

    // Params UBO: a single persistently mapped slice written once (the
    // material is an immutable snapshot).
    VkBuffer paramsBuffer = VK_NULL_HANDLE;
    VmaAllocation paramsAllocation = VK_NULL_HANDLE;
    void* paramsMapped = nullptr;
    paramsBuffer = createVmaBuffer(
        context.allocator, sizeof(MaterialParams), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT,
        VMA_MEMORY_USAGE_AUTO, paramsAllocation, &paramsMapped);
    const MaterialParams params{data.albedoTint, data.shininess};
    std::memcpy(paramsMapped, &params, sizeof(MaterialParams));
    VLK_VK_CHECK(vmaFlushAllocation(context.allocator, paramsAllocation, 0,
                                    sizeof(MaterialParams)));

    // Descriptor set: binding 0 = albedo texture, binding 1 = params
    // (UNIFORM_BUFFER_DYNAMIC; bound with offset 0 — the material's buffer
    // holds exactly one slice).
    VkDescriptorSetAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateInfo.descriptorPool = materialDescriptorPool;
    allocateInfo.descriptorSetCount = 1;
    allocateInfo.pSetLayouts = &materialSetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VLK_VK_CHECK(vkAllocateDescriptorSets(context.device, &allocateInfo, &set));

    VkDescriptorImageInfo imageInfo{};
    imageInfo.sampler = texture.sampler;
    imageInfo.imageView = texture.view;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = paramsBuffer;
    bufferInfo.offset = 0;
    bufferInfo.range = sizeof(MaterialParams);

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &imageInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = set;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[1].pBufferInfo = &bufferInfo;
    vkUpdateDescriptorSets(context.device, 2, writes, 0, nullptr);

    const uint32_t materialId = nextMaterialId++;
    MaterialGpu& materialGpu = materials[materialId];
    materialGpu.set = set;
    materialGpu.paramsBuffer = paramsBuffer;
    materialGpu.paramsAllocation = paramsAllocation;

    VLK_LOG_INFO("Material created (texture {}, tint ({:.3f}, {:.3f}, {:.3f}, {:.3f}), "
                 "shininess {})",
                 textureId, data.albedoTint.r, data.albedoTint.g, data.albedoTint.b,
                 data.albedoTint.a, data.shininess);
    return materialId;
}

void ResourceRegistry::destroyMaterial(const RenderDevice& context, uint32_t materialId) {
    const auto found = materials.find(materialId);
    if (found == materials.end())
        return;

    // The descriptor set may still be referenced by the last submitted frame;
    // go through the device idle before freeing (materials are destroyed
    // rarely).
    if (context.device != VK_NULL_HANDLE)
        VLK_VK_CHECK(vkDeviceWaitIdle(context.device));

    vkFreeDescriptorSets(context.device, materialDescriptorPool, 1, &found->second.set);
    vmaDestroyBuffer(context.allocator, found->second.paramsBuffer,
                     found->second.paramsAllocation);
    materials.erase(found);
}

const MaterialGpu* ResourceRegistry::findMaterial(uint32_t materialId) const {
    const auto found = materials.find(materialId);
    return found != materials.end() ? &found->second : nullptr;
}

// -- Editor offscreen-view exposure ---------------------------------------------------

bool ResourceRegistry::getOffscreenView(const PassGraph& graph, std::string_view targetName,
                                        Renderer::OffscreenViewInfo& out) const {
    const int32_t index = graph.indexOfTarget(targetName);
    if (index < 0)
        return false;
    const OffscreenTarget& target = graph.offscreenTargets[static_cast<size_t>(index)];
    out.imageView = target.view;
    out.sampler = target.sampler;
    out.generation = graph.runtimeGeneration;
    out.width = target.extent.width;
    out.height = target.extent.height;
    return true;
}

} // namespace render
} // namespace vlk
