#pragma once

#include "vlk/Core/Defines.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vlk {

/// One row of the editor's asset browser listing (ED-4): a folder or file
/// under the browser root, in depth-first order (a folder's children follow
/// it), carrying the metadata the browser row shows.
struct VLK_API BrowserRow {
    std::filesystem::path path;   // absolute location on disk
    std::string relPath;          // root-relative, '/' separators (stable key for the filter + UI ids)
    std::string name;             // file/folder name (display)
    int depth = 0;                // 0 = directly under the root
    bool isDirectory = false;
    std::uintmax_t sizeBytes = 0; // regular files only (0 for folders)
};

/// Headless model of the editor's asset browser panel (ED-4): a recursive
/// listing of the asset root (Paths::base()/assets/ in the editor) with a
/// substring filter, a Refresh rescan plus a 2 Hz auto-refresh tick, and the
/// double-click action mapping. No ImGui/Vulkan — the panel (Editor.cpp)
/// draws rows() and forwards user intent through actionFor() and the script
/// file helpers, which live here so tests can drive them headless.
///
/// The 2 Hz tick refreshes the LISTING only (names/sizes/rows follow the
/// directory state) — there are no asset hot-reload promises.
class VLK_API AssetBrowser {
public:
    /// The double-click/Enter action for a FILE (browser policy, testable
    /// headless):
    ///   .scene            -> OpenScene      (SceneManager::openScene, new tab)
    ///   .lua              -> EditScript     (script editor tab, full editing + save)
    ///   .png/.jpg/.jpeg   -> PreviewTexture (renderer texture view preview)
    ///   .gltf/.glb/.obj/.stl/.ply -> MeshInfo (read-only name/counts popup)
    ///   .vproj            -> OpenProject    (editor project file, ED-5)
    ///   anything else     -> None           (no action)
    enum class FileAction { None, OpenScene, EditScript, PreviewTexture, MeshInfo, OpenProject };
    static FileAction actionFor(const std::filesystem::path& file);

    // -- Script tab file I/O (the editor's script tabs save/load through
    //    these helpers; exposed testably per the ED-4 spec) -------------------
    /// Reads the whole file as text (binary read, no newline translation).
    /// False (logged) when the file cannot be read.
    static bool readScriptFile(const std::filesystem::path& path, std::string& out);
    /// Writes the buffer to disk, creating parent directories as needed.
    /// False (logged) when the write fails.
    static bool writeScriptFile(const std::filesystem::path& path, std::string_view contents);

    // -- Listing ---------------------------------------------------------------
    /// Points the browser at `root` and rescans immediately.
    void setRoot(const std::filesystem::path& root);
    const std::filesystem::path& root() const { return root_; }

    /// Case-insensitive substring filter over root-relative paths. Files
    /// match directly; a folder stays visible when it matches or when any
    /// descendant does (the tree stays navigable to the matches). Empty
    /// string disables the filter.
    void setFilter(std::string_view filter);
    const std::string& filter() const { return filter_; }

    /// Rescans the root with the current filter (the Refresh button; the
    /// auto-refresh tick runs the same rescan).
    void refresh();

    /// Auto-refresh tick (call once per frame with the elapsed time): a
    /// rescan runs at most every 0.5 s (2 Hz, ED-4 — the rescan IS the mtime
    /// poll: asset trees are small, so rescanning is cheaper than tracking
    /// per-entry mtimes and equally fresh).
    void tick(double elapsedSeconds);

    /// The filtered depth-first listing (a folder's rows follow it).
    const std::vector<BrowserRow>& rows() const { return rows_; }

private:
    std::filesystem::path root_;
    std::string filter_;
    std::string filterLower_;
    std::vector<BrowserRow> rows_;
    double pollAccumulator_ = 0.0;
};

} // namespace vlk
