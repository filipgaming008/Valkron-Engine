#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vlk {

/// The persisted working session (ED-5): the document a `.vproj` file holds.
/// Plain serializable struct — no virtual base, so the reflection macro's
/// vlkSerialize (generated without `override`) is exactly right. Round-trips
/// through the engine Serializer (JSON via JsonSerializer); missing keys on
/// load leave the values below in place.
struct VLK_API ProjectData {
    std::string name = "Untitled Project";
    /// Open scene files in TAB ORDER, stored asset-relative
    /// ("scenes/level_01.scene", resolved through fs::Paths::assetPath;
    /// absolute paths are accepted on load too). Untitled in-memory scenes
    /// have no file and are not persisted.
    std::vector<std::string> openScenes;
    /// Tab index (into openScenes) activated when the project opens. Clamped
    /// by the editor when scenes went missing or were skipped.
    int activeScene = 0;
    /// Recently opened/saved project files (most recent first), persisted
    /// with the project — the File > Open Recent Project submenu. Under the
    /// asset root paths are stored asset-relative, else absolute (normalized).
    std::vector<std::string> recentProjects;

    VLK_SERIALIZABLE_FIELDS(name, openScenes, activeScene, recentProjects)
};

/// Project file I/O (ED-5): reads/writes `.vproj` JSON documents — the
/// ProjectData fields at the document root; a { "project": {...} } wrapper
/// object is also accepted on load (mirrors the scene loader's tolerance of
/// the same wrapper). Static helpers so tests drive them headless; the editor
/// holds the live ProjectData + current path.
class VLK_API Project {
public:
    /// Reads a .vproj into `out` (missing keys keep `out`'s current values —
    /// start from a default-constructed ProjectData for the defaults). False
    /// when the file cannot be read or parsed (logged).
    static bool load(const std::filesystem::path& file, ProjectData& out);

    /// Writes `data` as JSON (2-space indent), creating parent directories.
    /// False when the write fails (logged).
    static bool save(const std::filesystem::path& file, const ProjectData& data);

    /// Moves `file` to the front of data.recentProjects (deduplicated, capped
    /// at `cap` entries). The stored form follows pathKey().
    static void touchRecent(ProjectData& data, const std::filesystem::path& file,
                            size_t cap = 10);

    /// The persisted form of a project path: asset-relative (forward slashes)
    /// when the file lives under the asset root (fs::Paths::base()/assets/),
    /// else the absolute normalized path.
    static std::string pathKey(const std::filesystem::path& file);

    /// Resolves a stored key back to a location: absolute keys as-is
    /// (normalized), anything else through fs::Paths::assetPath.
    static std::filesystem::path resolveKey(std::string_view key);
};

} // namespace vlk
