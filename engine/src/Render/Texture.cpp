#include "vlk/Render/Texture.hpp"

#include "vlk/Render/Renderer.hpp"

namespace vlk {

// Texture is a thin id-keyed handle: all GPU work (stb_image decode, upload,
// view + sampler creation) lives in Renderer.cpp where the Vulkan context
// and the id-keyed registry are in scope.

Texture Texture::create(Renderer& renderer, std::string_view assetPath) {
    Texture texture;
    texture.owner_ = &renderer;
    texture.id_ = renderer.createTextureFromAsset(assetPath);
    return texture;
}

Texture Texture::createFromMemory(Renderer& renderer, const uint8_t* data, size_t size) {
    Texture texture;
    texture.owner_ = &renderer;
    texture.id_ = renderer.createTextureFromMemory(data, size);
    return texture;
}

Texture Texture::createFromPixels(Renderer& renderer, uint32_t width, uint32_t height,
                                  const uint8_t* rgba) {
    Texture texture;
    texture.owner_ = &renderer;
    texture.id_ = renderer.createTextureFromPixels(width, height, rgba);
    return texture;
}

void Texture::destroy() {
    if (owner_ != nullptr && id_ != 0)
        owner_->destroyTexture(id_);
    id_ = 0;
    owner_ = nullptr;
}

} // namespace vlk
