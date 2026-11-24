#pragma once

#include "Core/Core.hpp"
#include "Renderer/API/RendererAPI.hpp"
#include "Renderer/Buffers.hpp"
#include "Renderer/Texture.hpp"

#include <memory>

namespace Valkron {

    class VALKRON_API RenderTarget {
        public:
            RenderTarget() = default;
            RenderTarget(int width, int height);
            ~RenderTarget();

            RenderTarget(const RenderTarget&) = delete;
            RenderTarget& operator=(const RenderTarget&) = delete;
            RenderTarget(RenderTarget&&) noexcept = default;
            RenderTarget& operator=(RenderTarget&&) noexcept = default;

            void create(int width, int height);
            void resize(int width, int height);
            void destroy();

            void bind() const;
            void unbind() const;

            bool isComplete() const;

            int getWidth() const { return m_width; }
            int getHeight() const { return m_height; }
            RendererId getColorTextureID() const;

        private:
            std::unique_ptr<FrameBuffer> m_frameBuffer;
            std::unique_ptr<Texture> m_colorTexture;
            std::unique_ptr<DepthBuffer> m_depthBuffer;
            int m_width = 0;
            int m_height = 0;
            bool m_created = false;
    };

}
