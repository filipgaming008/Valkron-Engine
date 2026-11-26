#include "vlk/Editor/AssetBrowser.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"

#include <algorithm>
#include <cctype>

namespace vlk {

// ---------------------------------------------------------------------------
// Action mapping + script file I/O
// ---------------------------------------------------------------------------

AssetBrowser::FileAction AssetBrowser::actionFor(const std::filesystem::path& file) {
    // fs::extension(): lowercased without the dot (directory dots ignored).
    const std::string ext = fs::extension(file.string());
    if (ext == "scene")
        return FileAction::OpenScene;
    if (ext == "lua")
        return FileAction::EditScript;
    if (ext == "png" || ext == "jpg" || ext == "jpeg")
        return FileAction::PreviewTexture;
    if (ext == "gltf" || ext == "glb" || ext == "obj" || ext == "stl" || ext == "ply")
        return FileAction::MeshInfo;
    if (ext == "vproj")
        return FileAction::OpenProject; // ED-5: project files open from the browser
    return FileAction::None;
}

bool AssetBrowser::readScriptFile(const std::filesystem::path& path, std::string& out) {
    if (!fs::readFileText(path.string(), out)) {
        VLK_LOG_ERROR("Editor: script file '{}' could not be read", path.string());
        return false;
    }
    return true;
}

bool AssetBrowser::writeScriptFile(const std::filesystem::path& path,
                                   std::string_view contents) {
    if (!fs::writeFileText(path.string(), contents)) {
        VLK_LOG_ERROR("Editor: script file '{}' could not be written", path.string());
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Listing
// ---------------------------------------------------------------------------

void AssetBrowser::setRoot(const std::filesystem::path& root) {
    root_ = root;
    pollAccumulator_ = 0.0;
    refresh();
}

void AssetBrowser::setFilter(std::string_view filter) {
    if (filter_ == filter)
        return;
    filter_ = std::string(filter);
    filterLower_.clear();
    filterLower_.reserve(filter_.size());
    for (const char c : filter_)
        filterLower_.push_back(
            static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    refresh();
}

void AssetBrowser::tick(double elapsedSeconds) {
    pollAccumulator_ += elapsedSeconds;
    if (pollAccumulator_ < 0.5)
        return; // 2 Hz budget not elapsed
    pollAccumulator_ = 0.0;
    refresh();
}

namespace {

/// Case-insensitive substring test against the (already lowercased) filter.
bool relPathMatches(const std::string& relPathLower, const std::string& filterLower) {
    return filterLower.empty() || relPathLower.find(filterLower) != std::string::npos;
}

/// Case-insensitive name ordering (stable folder/file order per directory).
bool nameLess(const std::filesystem::directory_entry& a,
              const std::filesystem::directory_entry& b) {
    std::string aName = a.path().filename().string();
    std::string bName = b.path().filename().string();
    std::transform(aName.begin(), aName.end(), aName.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::transform(bName.begin(), bName.end(), bName.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return aName < bName;
}

} // namespace

/// Depth-first pre-order scan: folders before their children, both name-
/// sorted per directory. Entries starting with '.' are skipped (editor
/// hygiene — VCS/build internals). Recursion is depth-capped against
/// pathological nesting / junction cycles.
void AssetBrowser::refresh() {
    rows_.clear();
    if (root_.empty())
        return;
    if (!fs::directoryExists(root_.string())) {
        VLK_LOG_WARN("Editor: asset browser root '{}' is not a readable directory",
                     root_.string());
        return;
    }

    // A full (unfiltered) depth-first build, then a backward visibility pass:
    // a row is visible when it matches the filter or (folders) when any
    // already-processed descendant does — descendants sit contiguously behind
    // their folder in pre-order, so a single backward sweep suffices.
    std::vector<BrowserRow> full;

    const auto walk = [&](const std::filesystem::path& dir, const std::string& rel,
                          const int depth, auto&& walkRef) -> void {
        if (depth > 64)
            return;
        std::error_code ec;
        std::vector<std::filesystem::directory_entry> folders;
        std::vector<std::filesystem::directory_entry> files;
        for (std::filesystem::directory_iterator it(dir, ec), end; it != end;
             it.increment(ec)) {
            if (ec)
                break;
            const std::string name = it->path().filename().string();
            if (!name.empty() && name.front() == '.')
                continue; // hidden entry
            if (it->is_directory(ec))
                folders.push_back(*it);
            else
                files.push_back(*it);
        }
        std::sort(folders.begin(), folders.end(), nameLess);
        std::sort(files.begin(), files.end(), nameLess);

        const auto joinRel = [&rel](const std::string& name) {
            return rel.empty() ? name : rel + "/" + name;
        };

        for (const std::filesystem::directory_entry& folder : folders) {
            const std::string childRel = joinRel(folder.path().filename().string());
            BrowserRow row;
            row.path = folder.path();
            row.relPath = childRel;
            row.name = folder.path().filename().string();
            row.depth = depth;
            row.isDirectory = true;
            full.push_back(std::move(row));
            walkRef(folder.path(), childRel, depth + 1, walkRef);
        }
        for (const std::filesystem::directory_entry& file : files) {
            std::error_code sizeError;
            const auto bytes = file.file_size(sizeError);
            BrowserRow row;
            row.path = file.path();
            row.relPath = joinRel(file.path().filename().string());
            row.name = file.path().filename().string();
            row.depth = depth;
            row.isDirectory = false;
            row.sizeBytes = sizeError ? 0 : bytes;
            full.push_back(std::move(row));
        }
    };
    walk(root_, {}, 0, walk);

    if (filterLower_.empty()) {
        rows_ = std::move(full);
        return;
    }

    std::vector<bool> visible(full.size(), false);
    for (size_t i = full.size(); i-- > 0;) {
        std::string lowered;
        lowered.reserve(full[i].relPath.size());
        for (const char c : full[i].relPath)
            lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        bool rowVisible = relPathMatches(lowered, filterLower_);
        if (!rowVisible && full[i].isDirectory) {
            // Visible when any descendant is (they are contiguous in
            // pre-order and already processed by this backward pass).
            for (size_t j = i + 1; j < full.size() && full[j].depth > full[i].depth; ++j) {
                if (visible[j]) {
                    rowVisible = true;
                    break;
                }
            }
        }
        visible[i] = rowVisible;
    }
    for (size_t i = 0; i < full.size(); ++i) {
        if (visible[i])
            rows_.push_back(std::move(full[i]));
    }
}

} // namespace vlk
