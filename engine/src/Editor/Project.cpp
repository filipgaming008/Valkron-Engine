#include "vlk/Editor/Project.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"

#include <utility>

namespace vlk {

// ---------------------------------------------------------------------------
// Project — .vproj file I/O
// ---------------------------------------------------------------------------

bool Project::load(const std::filesystem::path& file, ProjectData& out) {
    std::string text;
    if (!fs::readFileText(file.string(), text)) {
        VLK_LOG_ERROR("Editor: project file '{}' could not be read", file.string());
        return false;
    }
    SerializeNode tree;
    if (!JsonSerializer::fromJson(text, tree)) {
        VLK_LOG_ERROR("Editor: project file '{}' is not valid JSON", file.string());
        return false;
    }
    // Bare ProjectData fields at the root, or a { "project": {...} } wrapper
    // (the same tolerance the scene loader applies to {"scene": {...}}).
    const SerializeNode* root = &tree;
    if (const SerializeNode* wrapped = tree.find("project");
        wrapped != nullptr && wrapped->isObject())
        root = wrapped;
    if (!deserializeFromTree(*root, out)) {
        VLK_LOG_ERROR("Editor: project file '{}' is empty", file.string());
        return false;
    }
    return true;
}

bool Project::save(const std::filesystem::path& file, const ProjectData& data) {
    // serializeToTree mutates its operand (the Serializer visits T&); the
    // struct is tiny — copy instead of const-casting.
    ProjectData copy = data;
    const SerializeNode tree = serializeToTree(copy);
    if (!fs::writeFileText(file.string(), JsonSerializer::toJson(tree, 2))) {
        VLK_LOG_ERROR("Editor: project file '{}' could not be written", file.string());
        return false;
    }
    return true;
}

std::string Project::pathKey(const std::filesystem::path& file) {
    const std::filesystem::path normalized = file.lexically_normal();
    // Relative to the asset root when the file lives there (portable,
    // browser-shaped keys); absolute otherwise.
    const std::filesystem::path assetRoot = (fs::Paths::base() / "assets").lexically_normal();
    const std::filesystem::path relative = normalized.lexically_relative(assetRoot);
    if (!relative.empty()) {
        bool escapes = false;
        for (const std::filesystem::path& part : relative) {
            if (part == "..") {
                escapes = true;
                break;
            }
        }
        if (!escapes)
            return relative.generic_string();
    }
    return normalized.generic_string();
}

std::filesystem::path Project::resolveKey(std::string_view key) {
    // Braces: parens would be the most vexing parse (a function declaration).
    const std::filesystem::path path{std::string(key)};
    if (path.is_absolute())
        return path.lexically_normal();
    return fs::Paths::assetPath(key);
}

void Project::touchRecent(ProjectData& data, const std::filesystem::path& file,
                          size_t cap) {
    std::string key = pathKey(file);
    std::erase(data.recentProjects, key);
    data.recentProjects.insert(data.recentProjects.begin(), std::move(key));
    if (data.recentProjects.size() > cap)
        data.recentProjects.resize(cap);
}

} // namespace vlk
