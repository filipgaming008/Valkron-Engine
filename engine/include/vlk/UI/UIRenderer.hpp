#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/UI/Text.hpp"
#include "vlk/UI/Theme.hpp"
#include "vlk/UI/Widget.hpp"

#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace vlk {

class Renderer;

/// Abstract per-frame accumulator that widget paint hooks append to. The
/// production implementation lives inside UIRenderer (GPU ring buffer);
/// tests can fake it to exercise widget painting headless.
///
/// A frame's output is draws against one shared vertex buffer:
///   1. solid quads (sampled from a 1x1 white texture — color passes
///      through), SDF-shaped when appended through addSdfRect,
///   2. glyph runs (each sampled from its Font's coverage atlas),
///   3. RGBA texture quads (nine-slice panels; UI-3).
/// All three interleave in APPEND ORDER (a run-sequence number orders the
/// draws), so tree-order painting z-layers correctly across kinds.
class VLK_API UIBatch {
public:
    virtual ~UIBatch() = default;

    /// Appends one textured quad: exactly 6 vertices (TL, TR, BR / TL, BR,
    /// BL — triangle list, culling off). Callers should use addRect unless
    /// they need custom UVs.
    virtual void addQuad(std::array<UIVertex, 6> quad) = 0;

    /// Appends a run of glyph vertices that must sample `font`'s atlas.
    /// `vertices` is a flat list of 6-vertex glyph quads (see
    /// Font::appendTextQuads).
    virtual void addGlyphRun(Font& font, std::span<const UIVertex> vertices) = 0;

    /// Appends an SDF-shaped quad (UI-3): the fragment stage renders rounded
    /// corners + an optional border ring. `shape` = (width, height,
    /// cornerRadius, borderWidth) in px — the UVs of `quad` carry the pixel
    /// position within the rect. `ringOnly` masks the quad to the border band
    /// (the ring draws, the interior does not). The default flattens to
    /// addQuad so simple sinks (and existing fakes) keep seeing plain quads;
    /// the GPU sink splits the white-quad stream into runs per shape + border
    /// color, and record() pushes the params per draw (uniform-style state
    /// outside the 32-byte vertex).
    virtual void addSdfQuad(std::array<UIVertex, 6> quad, const glm::vec4& shape,
                            const glm::vec4& borderColor, bool ringOnly) {
        (void)shape;
        (void)borderColor;
        (void)ringOnly;
        addQuad(std::move(quad));
    }

    /// Pixel size of the texture asset (nine-slice brushes, UI-3); {0,0} when
    /// unavailable — callers fall back to the SDF path. The production sink
    /// lazily loads the texture (renderer's texture registry) on first query.
    virtual glm::vec2 textureSize(std::string_view assetPath) {
        (void)assetPath;
        return {0.0f, 0.0f};
    }

    /// Appends a quad sampling the RGBA texture at `assetPath` (nine-slice
    /// cells, UI-3). Quads with the same path coalesce into one draw; a path
    /// change splits the run (and re-binds). Default: unsupported (drops) —
    /// callers gate on textureSize() first.
    virtual void addTextureQuad(std::string_view assetPath,
                                std::array<UIVertex, 6> quad) {
        (void)assetPath;
        (void)quad;
    }

    /// The font text widgets fall back to when they carry no explicit font.
    /// Null means "no text rendering available" (labels draw nothing).
    virtual Font* font() const { return nullptr; }

    // -- Convenience builders (non-virtual) ----------------------------------

    /// Solid color quad over `rect` (skipped when either dimension is <= 0).
    /// UVs point at the white texture's texel center.
    void addRect(const UIRect& rect, const glm::vec4& color);

    /// SDF-shaped quad over `rect` (skipped when either dimension is <= 0):
    /// rounded corners + an optional border ring rendered in the fragment
    /// stage from `shape` = (width, height, cornerRadius, borderWidth) px.
    /// `borderColor` is the ring color; `ringOnly` masks to the ring (the
    /// border layer under a separate fill quad). UVs carry the pixel
    /// position within the rect.
    void addSdfRect(const UIRect& rect, const glm::vec4& color, const glm::vec4& shape,
                    const glm::vec4& borderColor, bool ringOnly = false);

    /// Text into the batch: bakes the glyph quads for `text` (top-left at
    /// `topLeft`, scaled by `scale`) and routes them to addGlyphRun.
    void addText(Font& font, std::string_view text, glm::vec2 topLeft,
                 const glm::vec4& color, float scale = 1.0f);
};

/// Game-UI batch renderer (milestone D). Owns every Vulkan object it needs
/// (pipeline, sampler descriptor sets, ring vertex buffer, glyph atlases) so
/// the Renderer facade stays untouched; it only consumes the facade's
/// ImGuiBackendInfo handshake (device/queue/final render pass) and records
/// into the command buffer the renderer opens for its final pass.
///
/// Frame flow:
///   1. init(Renderer&)            once, after the renderer is initialized.
///   2. buildFrame(root, fbSize)   once per frame, AFTER beginFrame()
///                                 returned a command buffer (the vertex
///                                 ring slices align with the renderer's
///                                 frames in flight) and BEFORE endFrame().
///   3. record(nativeCmd)          inside the open FINAL pass — wired by the
///                                 renderer's endFrame right after the ImGui
///                                 overlay (integration note: two 2-line
///                                 hooks in Renderer::endFrame).
///   4. shutdown()                 before the renderer shuts down.
class VLK_API UIRenderer {
public:
    static UIRenderer& get();

    UIRenderer(const UIRenderer&) = delete;
    UIRenderer& operator=(const UIRenderer&) = delete;

    /// Creates the GPU runtime against the renderer's final swapchain pass
    /// (from getImGuiBackendInfo). Returns false when the renderer is not
    /// initialized or the UI shaders were not compiled (UI stays unavailable;
    /// the app keeps running).
    bool init(Renderer& renderer);

    /// Tears the GPU runtime down (device idle first). Safe to call on an
    /// uninitialized or already shut down UIRenderer.
    void shutdown();

    bool initialized() const { return impl_ != nullptr; }

    /// Lays out + paints the widget tree into this frame's batch (quads for
    /// widget rects, glyph runs for text) and uploads the vertices into the
    /// ring slice this frame's record() will draw. No-op when not
    /// initialized. Call exactly once per submitted frame, after
    /// beginFrame() succeeded (see the class comment for the ring contract).
    void buildFrame(Node& widgetRoot, glm::vec2 framebufferSize);

    /// Records the built frame into an open render pass. `commandBufferNative`
    /// is the raw VkCommandBuffer the renderer opened its FINAL pass with.
    /// Must be called between the pass's begin/end; draws on top of whatever
    /// was rendered before it. No-op when uninitialized or when buildFrame
    /// produced nothing.
    void record(void* commandBufferNative);

    /// The shared default font ("fonts/DejaVuSans.ttf" baked at 32 px),
    /// baked + uploaded on first use. nullptr when the asset is missing.
    std::shared_ptr<Font> defaultFont();

    // -- Theming (UI-2) --------------------------------------------------------

    /// The active theme. Starts default-constructed (name "default", NO
    /// entries): widgets then resolve to their member defaults — the stock
    /// pre-theming look. One theme applies per build (buildFrame/paintWidgets
    /// pass); every widget resolves against it by its vlkTypeName().
    const Theme& theme() const { return theme_; }

    /// Replaces the active theme and re-arms scene-level theme hints (the
    /// next deserialized hint applies again). The canonical runtime switch;
    /// also how tests install a theme headless.
    void setTheme(Theme theme);

    /// Loads a theme file and installs it (setTheme semantics). Relative
    /// paths resolve against the asset base (fs::Paths::assetPath — scenes
    /// author hints as asset-relative, e.g. "themes/light.json"); absolute
    /// paths are used as-is. A missing/invalid file logs a warning, keeps the
    /// current theme and returns false.
    bool loadTheme(const std::filesystem::path& path);

    /// Scene-hint entry point (WidgetNode deserialization of a "theme" key).
    /// FIRST-LOADED-WINS: a hint applies only when none has been applied since
    /// the last explicit setTheme/loadTheme, so multiple hints in one scene
    /// load resolve to the FIRST (the root panel — it serializes before its
    /// descendants). A missing hint file is still consumed (logged).
    void applyThemeHint(const std::filesystem::path& path);

    /// Debug hook (temporary, added for UI-2 verification; zero cost unless
    /// armed): when VLK_UI_THEME_WATCH names a file, each call stats it and —
    /// whenever the file's write time changed — reads its first line as an
    /// asset-relative theme path and loadTheme()s it. That is a live theme
    /// switch without restarting the app: write "themes/light.json" into the
    /// watched file while the Sandbox runs. buildFrame calls this every frame
    /// once armed; public so tests can drive it headless.
    void updateThemeWatch();

private:
    UIRenderer() = default;
    ~UIRenderer();

    struct Impl;
    Impl* impl_ = nullptr;

    // Theming state lives OUTSIDE Impl: it survives shutdown/re-init cycles
    // and is readable headless (tests never init the GPU runtime).
    Theme theme_;
    bool themeHintConsumed_ = false;

    // VLK_UI_THEME_WATCH state (see updateThemeWatch).
    bool themeWatchArmed_ = false;
    std::filesystem::path themeWatchPath_;
    std::filesystem::file_time_type themeWatchModified_{};
};

} // namespace vlk
