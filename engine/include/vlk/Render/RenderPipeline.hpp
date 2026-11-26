#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Render/Renderer.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vlk {

/// Data description of one render pass inside a RenderPipeline. Passes are
/// pure data: the renderer turns them into Vulkan render passes, pipelines,
/// framebuffers and (for post passes) sampled-input descriptor sets.
///
/// Two pass kinds exist:
///  - "scene": renders application geometry (recorded between beginFrame()
///    and endFrame()) with a clear color into `target`.
///  - "post": draws a fullscreen triangle sampling `inputs[0]` (the color
///    texture of an offscreen target) into `target`.
///
/// A target is either "swapchain" or an offscreen target named by the pass
/// (any other string, sized by targetWidth/targetHeight; 0x0 follows the
/// swapchain extent).
struct VLK_API RenderPassDesc {
    std::string name = "pass";             // unique within a pipeline
    std::string kind = "scene";            // "scene" | "post"
    std::string target = "swapchain";      // "swapchain" | offscreen target name
    uint32_t targetWidth = 0;              // offscreen size (0x0 = swapchain extent)
    uint32_t targetHeight = 0;
    /// ED-8.1: which named camera view a scene pass renders ("game" — the
    /// default — or "editor"). Each view owns a camera UBO slice + descriptor
    /// set + bound CameraNode: setCamera() binds the game view,
    /// setEditorCamera() the editor view. Post passes ignore this field.
    std::string view = "game";             // scene passes: "game" | "editor"
    ClearColor clearColor;                 // scene passes
    std::string vertexShader = "shaders/triangle.vert";   // .vert/.frag stems;
    std::string fragmentShader = "shaders/triangle.frag"; // ".spv" appended by the loader
    std::vector<std::string> inputs;       // post passes: offscreen target names

    /// Serializes with the manifest keys used in render pipeline files; the
    /// clear color is stored under "clear" as an [r, g, b, a] array. On load
    /// the member-name alias "clearColor" is also accepted.
    void vlkSerialize(::vlk::Serializer& s) {
        s.field("name", name);
        s.field("kind", kind);
        s.field("target", target);
        s.field("targetWidth", targetWidth);
        s.field("targetHeight", targetHeight);
        s.field("view", view);
        if (s.isSaving() || !(s.raw().isObject() && s.raw().find("clearColor")))
            s.field("clear", clearColor);
        else
            s.field("clearColor", clearColor);
        s.field("vertexShader", vertexShader);
        s.field("fragmentShader", fragmentShader);
        s.field("inputs", inputs);
    }
};

/// An ordered list of render passes: the engine's rendering strategy as data.
/// The renderer executes the first "scene" pass against the command buffer
/// handed out by beginFrame() and runs every remaining pass in order inside
/// endFrame(); the final pass must target the swapchain (it is presented).
class VLK_API RenderPipeline {
public:
    RenderPipeline() = default;

    const std::vector<RenderPassDesc>& passes() const { return passes_; }

    /// Loose sanity check: at least one "scene" pass and a pass that ends up
    /// on the swapchain. The renderer applies stricter structural rules in
    /// applyPipeline() (first pass is the scene pass, exactly one swapchain
    /// pass and it must be last, post inputs must name existing targets).
    bool valid() const;

    /// Builds a pipeline from a manifest tree:
    ///     {"pipeline": {"passes": [ ...RenderPassDesc objects... ]}}
    /// Returns an empty (invalid) pipeline when the tree is malformed
    /// (details are logged).
    static RenderPipeline fromManifest(const SerializeNode& tree);

    /// Loads a manifest file from disk. Returns nullopt on any failure
    /// (missing file, parse error, invalid pipeline); details are logged.
    static std::optional<RenderPipeline> loadManifest(const std::filesystem::path& path);

private:
    friend class RenderPipelineBuilder;
    explicit RenderPipeline(std::vector<RenderPassDesc> passes)
        : passes_(std::move(passes)) {}

    std::vector<RenderPassDesc> passes_;
};

/// Assembles a RenderPipeline in code (the default pipeline is built this
/// way when no manifest is present).
class VLK_API RenderPipelineBuilder {
public:
    /// Appends a pass at the end of the list.
    RenderPipelineBuilder& addPass(RenderPassDesc desc);

    /// Inserts a pass before `existingName`; appends when no pass carries
    /// that name.
    RenderPipelineBuilder& insertBefore(std::string_view existingName, RenderPassDesc desc);

    /// Drops the pass called `name` (no-op when absent).
    RenderPipelineBuilder& removePass(std::string_view name);

    RenderPipeline build() const;

private:
    std::vector<RenderPassDesc> passes_;
};

} // namespace vlk
