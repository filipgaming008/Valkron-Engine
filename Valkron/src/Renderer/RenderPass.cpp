#include "Renderer/RenderPass.hpp"
#include "Renderer/RenderCommand.hpp"
#include "Renderer/Renderer.hpp"
#include "glad/gl.h"

namespace Valkron {

    void RenderPass::setTarget(RenderTarget* target) {
        m_target = target;
    }

    void RenderPass::setClearColor(const glm::vec4& color) {
        m_clearColor = color;
    }

    void RenderPass::setClearFlags(ClearFlags flags) {
        m_clearFlags = flags;
    }

    void RenderPass::begin() {
        int viewportWidth = 0;
        int viewportHeight = 0;

        if (m_target != nullptr) {
            m_target->bind();
            viewportWidth = m_target->getWidth();
            viewportHeight = m_target->getHeight();
        } else {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            viewportWidth = Renderer::getViewportWidth();
            viewportHeight = Renderer::getViewportHeight();
        }

        RenderCommand::setViewport(0, 0, viewportWidth, viewportHeight);
        RenderCommand::setClearColor(m_clearColor.r, m_clearColor.g, m_clearColor.b, m_clearColor.a);
        RenderCommand::clear(m_clearFlags.color, m_clearFlags.depth);
    }

    void RenderPass::end() {
        if (m_target != nullptr) {
            m_target->unbind();
        } else {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
    }

}
