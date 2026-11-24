#pragma once

#include "Core/Core.hpp"

#include <string>
#include <vector>

namespace Valkron {

    struct VALKRON_API Vertex {
        float position[3]  = {0.0f, 0.0f, 0.0f};
        float normal[3]    = {0.0f, 0.0f, 0.0f};
        float uv[2]        = {0.0f, 0.0f};
        float color[4]     = {1.0f, 1.0f, 1.0f, 1.0f};
    };

    class VALKRON_API Mesh {
        public:
            Mesh() = default;
            ~Mesh() = default;

            Mesh(const Mesh&) = default;
            Mesh(Mesh&&) noexcept = default;
            Mesh& operator=(const Mesh&) = default;
            Mesh& operator=(Mesh&&) noexcept = default;

            void setVertices(std::vector<Vertex> vertices) { m_vertices = std::move(vertices); }
            void setIndices(std::vector<unsigned int> indices) { m_indices = std::move(indices); }

            const std::vector<Vertex>& getVertices() const { return m_vertices; }
            const std::vector<unsigned int>& getIndices() const { return m_indices; }

            std::vector<Vertex>& getVerticesMutable() { return m_vertices; }
            std::vector<unsigned int>& getIndicesMutable() { return m_indices; }

            bool empty() const { return m_vertices.empty(); }

            static bool loadFromFile(const std::string& path, Mesh& outMesh);
            static bool loadFromOBJ(const std::string& path, Mesh& outMesh);
            static bool loadFromGLTF(const std::string& path, Mesh& outMesh);
            static bool loadFromPLY(const std::string& path, Mesh& outMesh);
            static bool loadFromSTL(const std::string& path, Mesh& outMesh);
            static bool loadFromFBX(const std::string& path, Mesh& outMesh);

        private:
            std::vector<Vertex> m_vertices;
            std::vector<unsigned int> m_indices;
    };

}
