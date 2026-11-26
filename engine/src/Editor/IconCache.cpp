#include "vlk/Editor/IconCache.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Render/Renderer.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"

// The ImGui/Vulkan wrap (this is the only editor TU outside Editor.cpp that
// touches ImGui — the header above stays third-party-free).
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>

#include <algorithm>
#include <cctype>
#include <utility>

namespace vlk {

// ---------------------------------------------------------------------------
// Manifest (headless)
// ---------------------------------------------------------------------------

bool IconCache::loadManifest(const std::filesystem::path& file) {
    std::string text;
    if (!fs::readFileText(file.string(), text)) {
        VLK_LOG_ERROR("Editor: icon manifest '{}' could not be read", file.string());
        return false;
    }
    SerializeNode tree;
    if (!JsonSerializer::fromJson(text, tree)) {
        VLK_LOG_ERROR("Editor: icon manifest '{}' is not valid JSON", file.string());
        return false;
    }
    // { "icons": { name -> {path, size} } } at the root, or a bare object of
    // name -> entry (the same tolerance the project loader applies).
    const SerializeNode* root = &tree;
    if (const SerializeNode* wrapped = tree.find("icons");
        wrapped != nullptr && wrapped->isObject())
        root = wrapped;
    if (!root->isObject()) {
        VLK_LOG_ERROR("Editor: icon manifest '{}' has no icon entries", file.string());
        return false;
    }

    // Parse into a scratch map first: a malformed manifest keeps the previous
    // one active (a half-read manifest would strand slots mid-frame).
    std::unordered_map<std::string, Entry> parsed;
    for (const auto& [name, node] : root->asObject()) {
        if (!node.isObject()) {
            VLK_LOG_WARN("Editor: icon manifest entry '{}' is not an object — skipped",
                         name);
            continue;
        }
        Entry entry;
        if (const SerializeNode* path = node.find("path");
            path != nullptr && path->isString())
            entry.info.assetPath = path->asString();
        if (const SerializeNode* size = node.find("size");
            size != nullptr && size->isNumber() && size->asFloat() >= 1.0)
            entry.info.displaySize = static_cast<int>(size->asFloat());
        if (entry.info.assetPath.empty()) {
            VLK_LOG_WARN("Editor: icon manifest entry '{}' has no path — skipped", name);
            continue;
        }
        parsed.emplace(name, std::move(entry));
    }
    if (parsed.empty()) {
        VLK_LOG_ERROR("Editor: icon manifest '{}' defines no usable icons", file.string());
        return false;
    }

    entries_ = std::move(parsed);
    manifestPath_ = file;
    VLK_LOG_INFO("Editor: icon manifest '{}' loaded: {} icons", file.string(),
                 entries_.size());
    return true;
}

void IconCache::clear() {
    // Headless helper: entries hold no GPU state here (tests own the GPU-free
    // path; the editor never calls this while sets are alive).
    entries_.clear();
    manifestPath_.clear();
    pendingFrees_.clear();
}

const IconInfo* IconCache::find(std::string_view name) const {
    const auto found = entries_.find(std::string(name));
    return found == entries_.end() ? nullptr : &found->second.info;
}

std::filesystem::path IconCache::resolvedPath(std::string_view name) const {
    const IconInfo* info = find(name);
    if (info == nullptr)
        return {};
    return fs::Paths::assetPath(info->assetPath);
}

bool IconCache::fileAvailable(std::string_view name) const {
    const std::filesystem::path path = resolvedPath(name);
    return !path.empty() && std::filesystem::exists(path);
}

std::string IconCache::fallbackGlyph(std::string_view name) {
    if (name == "folder" || name == "folder_open")
        return "[D]";
    if (name.starts_with("file"))
        return "[F]";
    return "[?]";
}

std::string IconCache::fileIconFor(std::string_view extension) {
    std::string ext{extension};
    if (!ext.empty() && ext.front() == '.')
        ext.erase(ext.begin());
    // case-insensitive
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == "scene")
        return "file_scene";
    if (ext == "lua")
        return "file_lua";
    if (ext == "png" || ext == "jpg" || ext == "jpeg")
        return "file_texture";
    if (ext == "gltf" || ext == "glb" || ext == "obj" || ext == "stl" || ext == "ply")
        return "file_mesh";
    if (ext == "wav" || ext == "ogg" || ext == "mp3" || ext == "flac")
        return "file_audio";
    if (ext == "ttf" || ext == "otf")
        return "file_font";
    if (ext == "vproj")
        return "file_project";
    return "file"; // known-but-unlisted and extensionless files alike
}

std::filesystem::path IconCache::defaultManifestPath() {
    return fs::Paths::assetPath("editor/icons.json");
}

std::vector<std::string> IconCache::manifestNames() const {
    std::vector<std::string> names;
    names.reserve(entries_.size());
    for (const auto& [name, entry] : entries_)
        names.push_back(name);
    std::sort(names.begin(), names.end());
    return names;
}

// ---------------------------------------------------------------------------
// GPU wrap (ImGui/Vulkan)
// ---------------------------------------------------------------------------

IconCache::Entry* IconCache::entry(std::string_view name) {
    const auto found = entries_.find(std::string(name));
    return found == entries_.end() ? nullptr : &found->second;
}

/// The ED-8 deferred-free rule: a replaced descriptor set is freed 8 editor
/// frames out (the ImGui draw data referencing it may live in the main
/// command buffer AND in the secondary viewports' backend-managed ring).
void IconCache::freeSetLater(void* set) {
    if (set != nullptr)
        pendingFrees_.push_back({set, frame_ + 8});
}

IconCache::Resolved IconCache::ensure(std::string_view name, Renderer* renderer) {
    Entry* slot = entry(name);
    if (slot == nullptr)
        return {State::Missing, nullptr, 16};
    if (slot->failed)
        return {State::Fallback, nullptr, slot->info.displaySize};
    if (renderer == nullptr)
        return {State::Fallback, nullptr, slot->info.displaySize}; // headless

    // Missing file: silent fallback (the loader would log an error on every
    // retry otherwise). Sticky until reload.
    const std::filesystem::path absolute = fs::Paths::assetPath(slot->info.assetPath);
    if (!std::filesystem::exists(absolute)) {
        slot->failed = true;
        if (!slot->fallbackLogged) {
            slot->fallbackLogged = true;
            VLK_LOG_WARN("Editor: icon '{}' fallback — '{}' does not exist", name,
                         slot->info.assetPath);
        }
        return {State::Fallback, nullptr, slot->info.displaySize};
    }

    // Load through the shared texture registry (cached by path; epoch bumps
    // whenever the store's identity changes).
    Renderer::OffscreenViewInfo info;
    if (!renderer->getTextureView(slot->info.assetPath, info) ||
        info.imageView == nullptr) {
        slot->failed = true;
        if (!slot->fallbackLogged) {
            slot->fallbackLogged = true;
            VLK_LOG_WARN("Editor: icon '{}' fallback — texture could not be loaded",
                         name);
        }
        return {State::Fallback, nullptr, slot->info.displaySize};
    }

    // Re-wrap when the GPU identity changed (fresh load, texture reload, or a
    // registry-wide epoch bump); the replaced set frees deferred.
    if (slot->descriptorSet == nullptr || slot->imageView != info.imageView ||
        slot->generation != info.generation) {
        freeSetLater(slot->descriptorSet);
        slot->descriptorSet =
            ImGui_ImplVulkan_AddTexture(static_cast<VkImageView>(info.imageView),
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        slot->imageView = info.imageView;
        slot->generation = info.generation;
        VLK_LOG_INFO("Editor: icon '{}' bound ('{}', texture epoch {})", name,
                     slot->info.assetPath, info.generation);
    }
    return {State::Ready, slot->descriptorSet, slot->info.displaySize};
}

size_t IconCache::reload(const std::filesystem::path& file, Renderer* renderer) {
    const std::filesystem::path manifestPath =
        file.empty() ? (manifestPath_.empty() ? defaultManifestPath() : manifestPath_)
                     : file;

    // The OLD manifest's paths — their textures sit in the texture registry's
    // path cache; they must be invalidated before the entry map is replaced
    // (the new manifest's map no longer knows them).
    std::vector<std::string> oldPaths;
    oldPaths.reserve(entries_.size());
    for (const auto& [name, entry] : entries_)
        oldPaths.push_back(entry.info.assetPath);

    // Parse the NEW manifest first: on failure nothing is invalidated and the
    // old manifest + textures stay active.
    if (!loadManifest(manifestPath))
        return 0;

    if (renderer != nullptr) {
        // Quiesce the GPU: in-flight frames' command buffers may still sample
        // the outgoing icon textures through the sets replaced below (the
        // same quiesce-then-free sequence the editor shutdown uses).
        renderer->waitIdle();
        // Drop every cached texture the OLD manifest had wrapped: the path
        // cache would otherwise keep serving the old pixels after a file
        // overwrite (hot swap = re-decode on the next ensure()). Harmless for
        // paths that never loaded.
        for (const std::string& path : oldPaths)
            renderer->invalidateTextureAsset(path);
    }

    // Force a full re-resolve: view/epoch pins are stale, and sets whose icon
    // left the manifest must be released. The failed/fallback-logged flags
    // reset here — the whole point of the action.
    for (auto& [name, entry] : entries_) {
        freeSetLater(entry.descriptorSet);
        entry.descriptorSet = nullptr;
        entry.imageView = nullptr;
        entry.generation = 0;
        entry.failed = false;
        entry.fallbackLogged = false;
    }
    VLK_LOG_INFO("Editor: icons reloaded from '{}' ({} icons) — re-wrapping",
                 manifestPath.string(), entries_.size());
    return entries_.size();
}

void IconCache::nextFrame() {
    ++frame_;
    for (size_t index = pendingFrees_.size(); index-- > 0;) {
        if (pendingFrees_[index].dueFrame > frame_)
            continue;
        ImGui_ImplVulkan_RemoveTexture(
            static_cast<VkDescriptorSet>(pendingFrees_[index].set));
        pendingFrees_.erase(pendingFrees_.begin() + static_cast<long>(index));
    }
}

void IconCache::freeAllNow() {
    for (auto& [name, entry] : entries_) {
        if (entry.descriptorSet != nullptr) {
            ImGui_ImplVulkan_RemoveTexture(
                static_cast<VkDescriptorSet>(entry.descriptorSet));
            entry.descriptorSet = nullptr;
        }
    }
    for (const PendingSetFree& pending : pendingFrees_)
        ImGui_ImplVulkan_RemoveTexture(static_cast<VkDescriptorSet>(pending.set));
    pendingFrees_.clear();
    // The pins reset with the sets: the next frame re-resolves from scratch
    // (used on the shutdown path — nothing draws afterwards).
    for (auto& [name, entry] : entries_) {
        entry.imageView = nullptr;
        entry.generation = 0;
    }
}

size_t IconCache::cachedSetCount() const {
    size_t count = 0;
    for (const auto& [name, entry] : entries_)
        if (entry.descriptorSet != nullptr)
            ++count;
    return count;
}

} // namespace vlk
