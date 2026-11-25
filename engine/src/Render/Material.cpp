#include "vlk/Render/Material.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Render/Renderer.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"

namespace vlk {

// -- helpers -------------------------------------------------------------------

/// Accepts absolute paths and cwd-relative paths as-is; anything else
/// resolves against the asset base.
static std::filesystem::path resolveMaterialPath(std::string_view path) {
    const std::filesystem::path candidate(path);
    if (candidate.is_absolute() || fs::fileExists(fs::normalized(path)))
        return candidate;
    return fs::Paths::assetPath(path);
}

// -- Material ------------------------------------------------------------------

Material Material::create(Renderer& renderer, const MaterialData& data) {
    Material material;
    material.owner_ = &renderer;
    material.id_ = renderer.createMaterial(data);
    return material;
}

Material Material::createFromManifest(Renderer& renderer, std::string_view manifestPath) {
    const std::filesystem::path path = resolveMaterialPath(manifestPath);
    const std::string pathText = path.string();

    std::string text;
    if (!fs::readFileText(pathText, text)) {
        VLK_LOG_ERROR("Material::createFromManifest: cannot read '{}'", pathText);
        return {};
    }

    SerializeNode tree;
    if (!JsonSerializer::fromJson(text, tree)) {
        VLK_LOG_ERROR("Material::createFromManifest: '{}' is not valid JSON", pathText);
        return {};
    }

    // Both layouts are accepted: a bare object of MaterialData fields or a
    // {"material": {...}} wrapper (matching the scene file style).
    const SerializeNode* dataNode = &tree;
    if (tree.isObject()) {
        if (const SerializeNode* wrapper = tree.find("material"); wrapper && wrapper->isObject())
            dataNode = wrapper;
    }
    if (!dataNode->isObject()) {
        VLK_LOG_ERROR("Material::createFromManifest: '{}' has no material object", pathText);
        return {};
    }

    MaterialData data;
    if (!deserializeFromTree(*dataNode, data)) {
        VLK_LOG_ERROR("Material::createFromManifest: '{}' has no material fields", pathText);
        return {};
    }
    return create(renderer, data);
}

void Material::destroy() {
    if (owner_ != nullptr && id_ != 0)
        owner_->destroyMaterial(id_);
    id_ = 0;
    owner_ = nullptr;
}

} // namespace vlk
