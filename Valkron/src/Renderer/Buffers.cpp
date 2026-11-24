#include "Renderer/Buffers.hpp"
#include "Core/Log.hpp"
#include "glad/gl.h"

namespace Valkron {

    VertexBuffer::VertexBuffer(const void* data, unsigned int size) {
        VALKRON_CORE_ASSERT(data != nullptr, "VertexBuffer data pointer must not be null");
        VALKRON_CORE_ASSERT(size > 0, "VertexBuffer size must be greater than zero");

        glGenBuffers(1, reinterpret_cast<GLuint*>(&m_rendererID));
        VALKRON_CORE_ASSERT(m_rendererID != 0, "Failed to generate VertexBuffer ID");
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(m_rendererID));
        glBufferData(GL_ARRAY_BUFFER, size, data, GL_STATIC_DRAW);
    }

    VertexBuffer::~VertexBuffer() {
        GLuint id = static_cast<GLuint>(m_rendererID);
        glDeleteBuffers(1, &id);
    }

    void VertexBuffer::bind() const {
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(m_rendererID));
    }

    void VertexBuffer::unbind() const {
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }

    IndexBuffer::IndexBuffer(const unsigned int* data, unsigned int count)
        : m_count(count) {
        VALKRON_CORE_ASSERT(data != nullptr, "IndexBuffer data pointer must not be null");
        VALKRON_CORE_ASSERT(count > 0, "IndexBuffer count must be greater than zero");

        glGenBuffers(1, reinterpret_cast<GLuint*>(&m_rendererID));
        VALKRON_CORE_ASSERT(m_rendererID != 0, "Failed to generate IndexBuffer ID");
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(m_rendererID));
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(count * sizeof(unsigned int)), data, GL_STATIC_DRAW);
    }

    IndexBuffer::~IndexBuffer() {
        GLuint id = static_cast<GLuint>(m_rendererID);
        glDeleteBuffers(1, &id);
    }

    void IndexBuffer::bind() const {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(m_rendererID));
    }

    void IndexBuffer::unbind() const {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }

    VertexArray::VertexArray() {
        glGenVertexArrays(1, reinterpret_cast<GLuint*>(&m_rendererID));
        VALKRON_CORE_ASSERT(m_rendererID != 0, "Failed to generate VertexArray ID");
    }

    VertexArray::~VertexArray() {
        GLuint id = static_cast<GLuint>(m_rendererID);
        glDeleteVertexArrays(1, &id);
    }

    void VertexArray::bind() const {
        glBindVertexArray(static_cast<GLuint>(m_rendererID));
    }

    void VertexArray::unbind() const {
        glBindVertexArray(0);
    }

    void VertexArray::addBuffer(const VertexBuffer& vertexBuffer, const VertexLayout& layout) {
        bind();
        vertexBuffer.bind();

        const auto& elements = layout.getElements();
        VALKRON_CORE_ASSERT(!elements.empty(), "VertexArray::addBuffer requires a non-empty vertex layout");
        VALKRON_CORE_ASSERT(layout.getStride() > 0, "Vertex layout stride must be greater than zero");

        std::size_t offset = 0;
        for (unsigned int i = 0; i < elements.size(); ++i) {
            const auto& element = elements[i];
            glEnableVertexAttribArray(i);
            glVertexAttribPointer(
                i,
                static_cast<GLint>(element.count),
                element.type,
                element.normalized,
                static_cast<GLsizei>(layout.getStride()),
                reinterpret_cast<const void*>(offset)
            );

            offset += static_cast<std::size_t>(element.count) * VertexBufferElement::getSizeOfType(element.type);
        }
    }

    DepthBuffer::DepthBuffer() {
        glGenRenderbuffers(1, reinterpret_cast<GLuint*>(&m_rendererID));
        VALKRON_CORE_ASSERT(m_rendererID != 0, "Failed to generate DepthBuffer ID");
    }

    DepthBuffer::~DepthBuffer() {
        GLuint id = static_cast<GLuint>(m_rendererID);
        glDeleteRenderbuffers(1, &id);
    }

    void DepthBuffer::bind() const {
        glBindRenderbuffer(GL_RENDERBUFFER, m_rendererID);
    }

    void DepthBuffer::unbind() const {
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
    }

    void DepthBuffer::allocateStorage(int width, int height) {
        VALKRON_CORE_ASSERT(width > 0 && height > 0, "DepthBuffer dimensions must be positive");
        bind();
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
        unbind();
    }

    FrameBuffer::FrameBuffer() {
        glGenFramebuffers(1, reinterpret_cast<GLuint*>(&m_rendererID));
        VALKRON_CORE_ASSERT(m_rendererID != 0, "Failed to generate FrameBuffer ID");
    }

    FrameBuffer::~FrameBuffer() {
        GLuint id = static_cast<GLuint>(m_rendererID);
        glDeleteFramebuffers(1, &id);
    }

    void FrameBuffer::bind(FramebufferTarget target) const {
        VALKRON_CORE_ASSERT(m_rendererID != 0, "Attempted to bind invalid FrameBuffer");
        GLenum glTarget = GL_FRAMEBUFFER;
        switch (target) {
            case FramebufferTarget::Read:    glTarget = GL_READ_FRAMEBUFFER; break;
            case FramebufferTarget::Draw:    glTarget = GL_DRAW_FRAMEBUFFER; break;
            case FramebufferTarget::ReadDraw: glTarget = GL_FRAMEBUFFER;     break;
        }
        glBindFramebuffer(glTarget, static_cast<GLuint>(m_rendererID));
    }

    void FrameBuffer::unbind() const {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void FrameBuffer::attachColorTexture(RendererId textureID, ColorAttachment attachment) const {
        VALKRON_CORE_ASSERT(textureID != 0, "Cannot attach invalid color texture ID to FrameBuffer");
        GLenum glAttachment = GL_COLOR_ATTACHMENT0;
        switch (attachment) {
            case ColorAttachment::Color0: glAttachment = GL_COLOR_ATTACHMENT0; break;
            case ColorAttachment::Color1: glAttachment = GL_COLOR_ATTACHMENT1; break;
            case ColorAttachment::Color2: glAttachment = GL_COLOR_ATTACHMENT2; break;
            case ColorAttachment::Color3: glAttachment = GL_COLOR_ATTACHMENT3; break;
        }
        glFramebufferTexture2D(GL_FRAMEBUFFER, glAttachment, GL_TEXTURE_2D, static_cast<GLuint>(textureID), 0);
    }

    void FrameBuffer::attachDepthBuffer(RendererId depthBufferID) const {
        VALKRON_CORE_ASSERT(depthBufferID != 0, "Cannot attach invalid depth buffer ID to FrameBuffer");
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, static_cast<GLuint>(depthBufferID));
    }

    bool FrameBuffer::isComplete() const {
        return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }

    void FrameBuffer::blitToDefault(int srcWidth, int srcHeight, int dstWidth, int dstHeight, uint32_t maskBits) const {
        VALKRON_CORE_ASSERT(srcWidth > 0 && srcHeight > 0, "Source framebuffer size must be positive");
        VALKRON_CORE_ASSERT(dstWidth > 0 && dstHeight > 0, "Destination framebuffer size must be positive");

        GLbitfield mask = 0;
        if (maskBits & static_cast<uint32_t>(BufferBit::Color))   mask |= GL_COLOR_BUFFER_BIT;
        if (maskBits & static_cast<uint32_t>(BufferBit::Depth))   mask |= GL_DEPTH_BUFFER_BIT;
        if (maskBits & static_cast<uint32_t>(BufferBit::Stencil)) mask |= GL_STENCIL_BUFFER_BIT;

        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_rendererID));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, srcWidth, srcHeight, 0, 0, dstWidth, dstHeight, mask, GL_LINEAR);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

}