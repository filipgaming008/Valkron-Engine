#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vlk {

class Renderer;

/// One manifest entry (ED-9): the icon's asset-relative PNG path plus the
/// square size it is drawn at (logical pixels).
struct VLK_API IconInfo {
    std::string assetPath; // asset-relative; Paths::assetPath() resolves it
    int displaySize = 16;  // drawn edge length in px
};

/// Editor icon cache (ED-9): hot-swappable icons for editor UI elements,
/// loaded from the manifest `app/assets/editor/icons.json` — semantic name ->
/// { asset-relative PNG path, display size }. The manifest is JSON through
/// the engine serializer (JsonSerializer); the Help menu's "Reload Icons"
/// re-reads it and re-resolves every icon, so replacing an icon is a file
/// overwrite (hot swap).
///
/// GPU side (ImGui/Vulkan — IconCache.cpp ONLY, this header stays
/// third-party-free): every icon texture goes through
/// `Renderer::getTextureView` (the shared texture registry — icon files load
/// through the same path materials use) and is wrapped into an ImGui
/// descriptor set via ImGui_ImplVulkan_AddTexture — the ED-4 preview
/// pattern: the set re-wraps when the view identity or the texture-store
/// epoch (generation) changes, and replaced sets free DEFERRED (8 editor
/// frames out — the ED-8 multi-viewport rule; an immediate free can fault
/// the GPU while the backend's secondary viewport command buffers still
/// reference them).
///
/// Fallback: an icon with no manifest entry, a missing PNG file, a failed
/// decode, or no renderer (headless) reports State::Fallback — the drawing
/// slot renders its text glyph instead (the pre-ED-9 UI: text transport
/// buttons, "[D]"/"[F]" browser row prefixes). Failed loads are sticky per
/// icon until "Reload Icons" (a per-frame retry would re-attempt the decode
/// every frame and spam the log).
class VLK_API IconCache {
public:
    /// Per-frame resolution of one icon slot.
    enum class State {
        Missing,  // no manifest entry under the name
        Fallback, // manifest entry exists but is not drawable (missing file,
                  // failed decode, or headless) — draw the text glyph
        Ready     // descriptorSet is a live ImGui texture
    };
    struct Resolved {
        State state = State::Missing;
        void* descriptorSet = nullptr; // valid when Ready (the .cpp casts it
                                       // back to VkDescriptorSet)
        int displaySize = 16;          // drawn edge length in px
    };

    // -- Manifest (headless, testable) -----------------------------------------
    /// Reads `file` (JSON: { "icons": { <name>: { "path", "size" } } } — a
    /// bare object of name -> entry is tolerated, mirroring the project
    /// loader). False (logged) when unreadable/unparsable or when an entry is
    /// malformed (bad entries are skipped individually) — the PREVIOUS
    /// manifest stays active on failure.
    bool loadManifest(const std::filesystem::path& file);
    /// Drops the manifest + every cached entry (no GPU work).
    void clear();
    /// Icons in the active manifest.
    size_t manifestSize() const { return entries_.size(); }
    /// The manifest entry for `name` (nullptr = unknown icon name).
    const IconInfo* find(std::string_view name) const;
    /// The manifest's icon names (sorted — stable logs/tests).
    std::vector<std::string> manifestNames() const;
    /// The entry's PNG resolved against the asset root (empty for an unknown
    /// name).
    std::filesystem::path resolvedPath(std::string_view name) const;
    /// True when the entry's PNG exists on disk (the headless fallback probe
    /// — the same missing-file rule ensure() applies before a GPU load).
    bool fileAvailable(std::string_view name) const;

    /// The text glyph a slot draws while its icon is unavailable (ASCII —
    /// the default ImGui font carries no icon-glyph coverage): "[D]" for
    /// folders, "[F]" for files, "[?]" otherwise (the pre-ED-9 browser
    /// glyphs; slots with a better native fallback — the transport buttons'
    /// text labels — use that instead).
    static std::string fallbackGlyph(std::string_view name);
    /// The semantic icon name for a file EXTENSION in the asset browser
    /// ("file_lua", "file_texture", ...; the leading dot is optional, an
    /// empty extension maps to the generic "file").
    static std::string fileIconFor(std::string_view extension);

    /// The shipped manifest's asset-relative location
    /// ("editor/icons.json" under the asset root).
    static std::filesystem::path defaultManifestPath();

    // -- GPU wrap (ImGui/Vulkan in IconCache.cpp) ---------------------------------
    /// Per-frame resolve of slot `name` (called from the drawing code every
    /// frame; cheap once wrapped). Wraps/rewraps the texture as needed —
    /// ED-4 pattern: view identity + epoch probes, replaced sets free
    /// deferred. `renderer == nullptr` (headless) is the pure
    /// manifest/fallback logic.
    Resolved ensure(std::string_view name, Renderer* renderer);
    /// "Reload Icons": re-reads the manifest at `file` (an empty `file`
    /// re-reads the last successful manifest path) and re-resolves every
    /// icon from disk: overwritten PNG files re-decode (the texture
    /// registry's path cache is invalidated through the renderer facade),
    /// missing files get another chance (the fallback lifts when the file is
    /// restored). Idempotent; returns the (new) manifest's icon count — 0
    /// when the re-read failed (the old manifest + textures stay active).
    /// GPU-less (renderer == nullptr) reloads the manifest only.
    size_t reload(const std::filesystem::path& file, Renderer* renderer);
    /// Frame tick (from Editor::render, next to the other deferred drains):
    /// bumps the frame counter and frees descriptor sets replaced 8+ frames
    /// ago.
    void nextFrame();
    /// Frees every cached descriptor set NOW — shutdown only, after the
    /// renderer's waitIdle() (the editor's shutdown sequence: quiesce, drain
    /// the deferred queue, then free the live sets).
    void freeAllNow();
    /// Live wrapped descriptor sets (log/verification).
    size_t cachedSetCount() const;

private:
    /// One cache entry: manifest info + the wrapped GPU identity.
    struct Entry {
        IconInfo info;
        void* descriptorSet = nullptr; // ImGui texture (null until wrapped)
        void* imageView = nullptr;     // view identity the set wraps
        uint32_t generation = 0;       // texture-store epoch the set wrapped
        bool failed = false;           // load attempt failed -> fallback
                                       // until reload
        bool fallbackLogged = false;
    };

    Entry* entry(std::string_view name);
    void freeSetLater(void* set);

    std::filesystem::path manifestPath_; // last successful load (reload default)
    std::unordered_map<std::string, Entry> entries_;
    struct PendingSetFree {
        void* set = nullptr;
        uint64_t dueFrame = 0;
    };
    std::vector<PendingSetFree> pendingFrees_;
    uint64_t frame_ = 0;
};

} // namespace vlk
