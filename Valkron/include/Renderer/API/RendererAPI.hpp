#pragma once

#include "Core/Core.hpp"
#include "glm/glm.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace Valkron {

    using RendererId = uint32_t;

    enum class RendererAPIType {
        None = 0,
        OpenGL = 1
    };

    enum class FramebufferTarget : uint32_t {
        Read = 0,
        Draw = 1,
        ReadDraw = 2
    };

    enum class ColorAttachment : uint32_t {
        Color0 = 0,
        Color1 = 1,
        Color2 = 2,
        Color3 = 3
    };

    enum class BufferBit : uint32_t {
        Color = 1,
        Depth = 2,
        Stencil = 4
    };

    class VALKRON_API RendererAPI {
        public:
            virtual ~RendererAPI() = default;

            virtual void init() = 0;
            virtual void setViewport(int x, int y, int width, int height) = 0;
            virtual void setClearColor(float red, float green, float blue, float alpha) = 0;
            virtual void clear(bool clearColor = true, bool clearDepth = true) = 0;

            virtual void useShader(RendererId shaderID) = 0;
            virtual void bindVertexArray(RendererId vaoID) = 0;
            virtual void bindTexture(RendererId textureID, uint32_t slot = 0) = 0;
            virtual void drawIndexed(RendererId indexBufferID, uint32_t indexCount) = 0;

            virtual void setUniformMat4(RendererId shaderID, const std::string& name, const glm::mat4& matrix) = 0;
            virtual void setUniformVec4(RendererId shaderID, const std::string& name, const glm::vec4& vector) = 0;
            virtual void setUniformFloat(RendererId shaderID, const std::string& name, float value) = 0;
            virtual void setUniformInt(RendererId shaderID, const std::string& name, int value) = 0;

            virtual void setDepthTest(bool enabled) = 0;

            static std::unique_ptr<RendererAPI> Create(RendererAPIType type);
            static RendererAPIType getAPI() { return s_api; }

        protected:
            static RendererAPIType s_api;
    };

}
