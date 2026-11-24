#include "Renderer/GpuMesh.hpp"
#include "Core/Log.hpp"
#include "glad/gl.h"

namespace Valkron {

    GpuMesh::~GpuMesh() {
        release();
    }

    GpuMesh::GpuMesh(GpuMesh&& other) noexcept
        : m_vao(other.m_vao)
        , m_vbo(other.m_vbo)
        , m_ibo(other.m_ibo)
        , m_indexCount(other.m_indexCount)
        , m_uploaded(other.m_uploaded) {
        other.m_vao = 0;
        other.m_vbo = 0;
        other.m_ibo = 0;
        other.m_indexCount = 0;
        other.m_uploaded = false;
    }

    GpuMesh& GpuMesh::operator=(GpuMesh&& other) noexcept {
        if (this != &other) {
            release();
            m_vao = other.m_vao;
            m_vbo = other.m_vbo;
            m_ibo = other.m_ibo;
            m_indexCount = other.m_indexCount;
            m_uploaded = other.m_uploaded;
            other.m_vao = 0;
            other.m_vbo = 0;
            other.m_ibo = 0;
            other.m_indexCount = 0;
            other.m_uploaded = false;
        }
        return *this;
    }

    void GpuMesh::release() {
        if (m_ibo != 0) { glDeleteBuffers(1, reinterpret_cast<GLuint*>(&m_ibo)); m_ibo = 0; }
        if (m_vbo != 0) { glDeleteBuffers(1, reinterpret_cast<GLuint*>(&m_vbo)); m_vbo = 0; }
        if (m_vao != 0) { glDeleteVertexArrays(1, reinterpret_cast<GLuint*>(&m_vao)); m_vao = 0; }
        m_uploaded = false;
        m_indexCount = 0;
    }

    void GpuMesh::upload(const Mesh& mesh) {
        release();

        if (mesh.empty()) {
            LOG_WARN("GpuMesh::upload: mesh has no vertices");
            return;
        }

        const auto& vertices = mesh.getVertices();
        const auto& indices = mesh.getIndices();

        GLuint vao = 0, vbo = 0, ibo = 0;

        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);

        glGenBuffers(1, &vbo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(vertices.size() * sizeof(Vertex)),
                     vertices.data(),
                     GL_STATIC_DRAW);

        if (!indices.empty()) {
            glGenBuffers(1, &ibo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(indices.size() * sizeof(unsigned int)),
                         indices.data(),
                         GL_STATIC_DRAW);
            m_indexCount = static_cast<unsigned int>(indices.size());
        } else {
            m_indexCount = static_cast<unsigned int>(vertices.size());
        }

        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<void*>(offsetof(Vertex, position)));

        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<void*>(offsetof(Vertex, normal)));

        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<void*>(offsetof(Vertex, uv)));

        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<void*>(offsetof(Vertex, color)));

        glBindVertexArray(0);

        m_vao = static_cast<RendererId>(vao);
        m_vbo = static_cast<RendererId>(vbo);
        m_ibo = static_cast<RendererId>(ibo);
        m_uploaded = true;
    }

    void GpuMesh::draw() const {
        if (!m_uploaded || m_vao == 0) {
            return;
        }

        glBindVertexArray(static_cast<GLuint>(m_vao));

        if (m_ibo != 0) {
            glDrawElements(GL_TRIANGLES,
                           static_cast<GLsizei>(m_indexCount),
                           GL_UNSIGNED_INT,
                           nullptr);
        } else {
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(m_indexCount));
        }

        glBindVertexArray(0);
    }

}
