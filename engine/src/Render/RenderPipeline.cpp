#include "vlk/Render/RenderPipeline.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"

#include <algorithm>
#include <utility>

namespace vlk {

// ---------------------------------------------------------------------------
// RenderPipeline
// ---------------------------------------------------------------------------

bool RenderPipeline::valid() const {
    if (passes_.empty())
        return false;
    bool hasScenePass = false;
    bool hasSwapchainPass = false;
    for (const RenderPassDesc& desc : passes_) {
        hasScenePass |= (desc.kind == "scene");
        hasSwapchainPass |= (desc.target == "swapchain");
    }
    return hasScenePass && hasSwapchainPass;
}

RenderPipeline RenderPipeline::fromManifest(const SerializeNode& tree) {
    const SerializeNode* pipelineNode = tree.find("pipeline");
    if (pipelineNode == nullptr || !pipelineNode->isObject()) {
        VLK_LOG_ERROR("Render pipeline manifest: missing 'pipeline' object");
        return RenderPipeline{};
    }

    const SerializeNode* passesNode = pipelineNode->find("passes");
    if (passesNode == nullptr || !passesNode->isArray()) {
        VLK_LOG_ERROR("Render pipeline manifest: missing 'pipeline.passes' array");
        return RenderPipeline{};
    }

    std::vector<RenderPassDesc> passes;
    passes.reserve(passesNode->asArray().size());
    for (const SerializeNode& entry : passesNode->asArray()) {
        if (!entry.isObject()) {
            VLK_LOG_ERROR("Render pipeline manifest: pass entries must be objects");
            return RenderPipeline{};
        }
        RenderPassDesc desc;
        Serializer serializer(const_cast<SerializeNode&>(entry), false);
        desc.vlkSerialize(serializer);
        passes.push_back(std::move(desc));
    }
    return RenderPipeline(std::move(passes));
}

std::optional<RenderPipeline> RenderPipeline::loadManifest(const std::filesystem::path& path) {
    const std::string pathText = path.string();

    std::string contents;
    if (!fs::fileExists(pathText) || !fs::readFileText(pathText, contents)) {
        VLK_LOG_INFO("Render pipeline manifest '{}' not found", pathText);
        return std::nullopt;
    }

    SerializeNode tree;
    if (!JsonSerializer::fromJson(contents, tree)) {
        VLK_LOG_ERROR("Render pipeline manifest '{}' could not be parsed", pathText);
        return std::nullopt;
    }

    RenderPipeline pipeline = fromManifest(tree);
    if (!pipeline.valid()) {
        VLK_LOG_ERROR("Render pipeline manifest '{}' does not describe a usable pipeline "
                      "(needs at least one scene pass targeting the swapchain)", pathText);
        return std::nullopt;
    }
    return pipeline;
}

// ---------------------------------------------------------------------------
// RenderPipelineBuilder
// ---------------------------------------------------------------------------

RenderPipelineBuilder& RenderPipelineBuilder::addPass(RenderPassDesc desc) {
    passes_.push_back(std::move(desc));
    return *this;
}

RenderPipelineBuilder& RenderPipelineBuilder::insertBefore(std::string_view existingName,
                                                           RenderPassDesc desc) {
    auto position = std::find_if(passes_.begin(), passes_.end(), [existingName](const RenderPassDesc& desc) {
        return desc.name == existingName;
    });
    if (position == passes_.end())
        passes_.push_back(std::move(desc));
    else
        passes_.insert(position, std::move(desc));
    return *this;
}

RenderPipelineBuilder& RenderPipelineBuilder::removePass(std::string_view name) {
    std::erase_if(passes_, [name](const RenderPassDesc& desc) { return desc.name == name; });
    return *this;
}

RenderPipeline RenderPipelineBuilder::build() const {
    return RenderPipeline(passes_);
}

} // namespace vlk
