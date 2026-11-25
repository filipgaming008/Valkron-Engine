#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Serialize/Serialize.hpp"

#include <glm/glm.hpp>

#include <string>
#include <string_view>

namespace vlk {

class Renderer;

/// Per-material constants (Blinn-Phong albedo tint + specular exponent) plus
/// the albedo texture: either an asset path (loaded and cached by the
/// renderer) or an already-uploaded Texture::id() for procedural textures.
/// When neither is set the renderer binds a 1x1 white fallback. Serializes
/// to/from .mat JSON manifests.
struct VLK_API MaterialData {
    glm::vec4 albedoTint{1.0f};
    std::string texturePath;      // "" = no path (textureId or white fallback)
    float shininess = 32.0f;
    /// Handle id of a Texture created via Texture::create*/createFromPixels;
    /// used when texturePath is empty, ignored otherwise.
    uint32_t textureId = 0;

    VLK_SERIALIZABLE_FIELDS(albedoTint, texturePath, shininess, textureId)
};

/// Immutable material snapshot: the renderer keeps a descriptor set
/// (binding 0: albedo texture — or the white fallback when the path is
/// empty/unloadable; binding 1: material params UBO with the tint and
/// shininess) that drawMesh() binds per object. Create once, draw on many
/// frames; destroy() before the renderer shuts down. Copies share the same
/// GPU resources. The material must not outlive the texture it references
/// (destroy materials before their textures).
class VLK_API Material {
public:
    Material() = default;

    /// Uploads the material: resolves the texture (loading/caching by path
    /// inside the renderer), writes the params UBO and allocates the
    /// descriptor set. The renderer must be initialized. Always succeeds —
    /// unloadable texture paths fall back to white (logged).
    static Material create(Renderer& renderer, const MaterialData& data);

    /// Loads a .mat JSON manifest: either a bare MaterialData object or a
    /// {"material": {...}} wrapper. Returns an invalid material on failure
    /// (details are logged).
    static Material createFromManifest(Renderer& renderer, std::string_view manifestPath);

    /// Releases the descriptor set + params buffer. Safe on
    /// default-constructed or already-destroyed materials; waits for the
    /// device idle first.
    void destroy();

    bool valid() const { return owner_ != nullptr && id_ != 0; }
    uint32_t id() const { return id_; }

private:
    friend class Renderer;
    uint32_t id_ = 0;         // renderer keeps the descriptor set keyed by id
    Renderer* owner_ = nullptr;
};

} // namespace vlk
