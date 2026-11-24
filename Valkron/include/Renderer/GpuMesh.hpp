#pragma once

#include "Core/Core.hpp"
#include "Renderer/API/RendererAPI.hpp"
#include "Renderer/Mesh.hpp"

#include <memory>

namespace Valkron {

    class VALKRON_API GpuMesh {
        public:
            GpuMesh() = default;
            ~GpuMesh();

            GpuMesh(const GpuMesh&) = delete;
            GpuMesh& operator=(const GpuMesh&) = delete;
            GpuMesh(GpuMesh&& other) noexcept;
            GpuMesh& operator=(GpuMesh&& other) noexcept;

            void upload(const Mesh& mesh);
            void draw() const;

            bool isUploaded() const { return m_uploaded; }
            unsigned int getIndexCount() const { return m_indexCount; }

        private:
            void release();

            RendererId m_vao = 0;
            RendererId m_vbo = 0;
            RendererId m_ibo = 0;
            unsigned int m_indexCount = 0;
            bool m_uploaded = false;
    };

}
