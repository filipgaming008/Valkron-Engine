#include "Renderer/UniformBuffer.hpp"
#include "Core/Log.hpp"
#include "glad/gl.h"

namespace Valkron {

    UniformBuffer::UniformBuffer(std::size_t size, uint32_t binding)
        : m_binding(binding), m_size(size) {
        VALKRON_CORE_ASSERT(size > 0, "UniformBuffer size must be greater than zero");

        glGenBuffers(1, reinterpret_cast<GLuint*>(&m_rendererID));
        VALKRON_CORE_ASSERT(m_rendererID != 0, "Failed to generate UniformBuffer ID");

        glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(m_rendererID));
        glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(size), nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);

        glBindBufferBase(GL_UNIFORM_BUFFER, binding, static_cast<GLuint>(m_rendererID));
    }

    UniformBuffer::~UniformBuffer() {
        if (m_rendererID != 0) {
            GLuint id = static_cast<GLuint>(m_rendererID);
            glDeleteBuffers(1, &id);
            m_rendererID = 0;
        }
    }

    void UniformBuffer::setData(const void* data, std::size_t size, std::size_t offset) const {
        VALKRON_CORE_ASSERT(data != nullptr, "UniformBuffer::setData requires non-null data");
        VALKRON_CORE_ASSERT(offset + size <= m_size, "UniformBuffer setData range exceeds buffer size");

        glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(m_rendererID));
        glBufferSubData(GL_UNIFORM_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(size), data);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }

    void UniformBuffer::bind() const {
        glBindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(m_rendererID));
    }

    void UniformBuffer::unbind() const {
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }

}
