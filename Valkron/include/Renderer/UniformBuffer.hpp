#pragma once

#include "Core/Core.hpp"
#include "Renderer/API/RendererAPI.hpp"

#include <cstddef>

namespace Valkron {

    class VALKRON_API UniformBuffer {
        public:
            UniformBuffer(std::size_t size, uint32_t binding);
            ~UniformBuffer();

            UniformBuffer(const UniformBuffer&) = delete;
            UniformBuffer& operator=(const UniformBuffer&) = delete;

            void setData(const void* data, std::size_t size, std::size_t offset = 0) const;
            void bind() const;
            void unbind() const;

            RendererId getID() const { return m_rendererID; }
            uint32_t getBinding() const { return m_binding; }
            std::size_t getSize() const { return m_size; }

        private:
            RendererId m_rendererID = 0;
            uint32_t m_binding = 0;
            std::size_t m_size = 0;
    };

}
