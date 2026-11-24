#include "Renderer/RenderTarget.hpp"
#include "Core/Log.hpp"
#include "glad/gl.h"

namespace Valkron {

    RenderTarget::RenderTarget(int width, int height) {
        create(width, height);
    }

    RenderTarget::~RenderTarget() {
        destroy();
    }

    void RenderTarget::create(int width, int height) {
        if (width <= 0 || height <= 0) {
            LOG_ERROR("RenderTarget::create: invalid dimensions " + std::to_string(width) + "x" + std::to_string(height));
            return;
        }

        destroy();

        m_width = width;
        m_height = height;

        m_colorTexture = std::make_unique<Texture>();
        m_colorTexture->createEmpty(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);

        m_depthBuffer = std::make_unique<DepthBuffer>();
        m_depthBuffer->allocateStorage(width, height);

        m_frameBuffer = std::make_unique<FrameBuffer>();
        m_frameBuffer->attachColorTexture(m_colorTexture->getID(), ColorAttachment::Color0);
        m_frameBuffer->attachDepthBuffer(m_depthBuffer->getID());

        if (!m_frameBuffer->isComplete()) {
            LOG_ERROR("RenderTarget::create: framebuffer is incomplete");
        }

        m_created = true;
    }

    void RenderTarget::resize(int width, int height) {
        if (width <= 0 || height <= 0) {
            return;
        }
        if (width == m_width && height == m_height) {
            return;
        }
        create(width, height);
    }

    void RenderTarget::destroy() {
        m_frameBuffer.reset();
        m_colorTexture.reset();
        m_depthBuffer.reset();
        m_width = 0;
        m_height = 0;
        m_created = false;
    }

    void RenderTarget::bind() const {
        if (!m_created || !m_frameBuffer) {
            return;
        }
        m_frameBuffer->bind(FramebufferTarget::Draw);
    }

    void RenderTarget::unbind() const {
        if (m_frameBuffer) {
            m_frameBuffer->unbind();
        }
    }

    bool RenderTarget::isComplete() const {
        if (!m_created || !m_frameBuffer) {
            return false;
        }
        return m_frameBuffer->isComplete();
    }

    RendererId RenderTarget::getColorTextureID() const {
        if (!m_colorTexture) {
            return 0;
        }
        return m_colorTexture->getID();
    }

}
