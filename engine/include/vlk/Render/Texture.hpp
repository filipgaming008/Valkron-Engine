#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace vlk {

class Renderer;

/// Handle to an RGBA8 (sRGB) texture uploaded through the renderer's VMA
/// allocator: stb_image decode (or raw pixel upload) -> device-local image +
/// image view + linear wrap sampler. Create once, sample on many frames;
/// destroy() before the renderer shuts down. Copies share the same GPU
/// resources. Texture images are stored id-keyed inside the renderer, so the
/// public class stays Vulkan-free.
///
/// NOTE: no mipmap chain is generated yet — a single mip level is uploaded
/// (min/mag linear, no minification filtering quality). Materials must not
/// keep sampling a texture after its destroy().
class VLK_API Texture {
public:
    Texture() = default;

    /// Loads an image file (PNG/JPEG/TGA/BMP/...) via stb_image (forced 4
    /// channels) and uploads it as R8G8B8A8_SRGB. Relative paths resolve
    /// against the asset base. Returns an invalid texture on failure
    /// (details are logged). The renderer must be initialized.
    static Texture create(Renderer& renderer, std::string_view assetPath);

    /// Same as create() for in-memory image bytes (tests + editor atlases).
    static Texture createFromMemory(Renderer& renderer, const uint8_t* data, size_t size);

    /// Uploads raw RGBA8 pixels (4 * width * height bytes) without decoding —
    /// procedural textures and small editor atlases.
    static Texture createFromPixels(Renderer& renderer, uint32_t width, uint32_t height,
                                    const uint8_t* rgba);

    /// Releases the GPU image. Safe to call on default-constructed or
    /// already-destroyed textures; waits for the device idle first, so a
    /// frame still in flight is fine. The renderer-owned 1x1 white fallback
    /// texture is never handed out as a Texture handle and cannot be
    /// destroyed through this path.
    void destroy();

    bool valid() const { return owner_ != nullptr && id_ != 0; }
    uint32_t id() const { return id_; }

private:
    friend class Renderer;
    uint32_t id_ = 0;         // renderer keeps the real Vk image/view/sampler keyed by id
    Renderer* owner_ = nullptr;
};

} // namespace vlk
