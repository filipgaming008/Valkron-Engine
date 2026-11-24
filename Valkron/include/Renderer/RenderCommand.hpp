#pragma once

#include "Core/Core.hpp"
#include "Renderer/API/RendererAPI.hpp"
#include <memory>

namespace Valkron {

    class VALKRON_API RenderCommand {
        public:
            static void init();
            static void setViewport(int x, int y, int width, int height);
            static void setClearColor(float red, float green, float blue, float alpha);
            static void clear(bool clearColor = true, bool clearDepth = true);
            static void setDepthTest(bool enabled);

            static void useShader(RendererId shaderID);
            static void bindVertexArray(RendererId vaoID);
            static void bindTexture(RendererId textureID, uint32_t slot = 0);
            static void drawIndexed(RendererId indexBufferID, uint32_t indexCount);

            static void setUniformMat4(RendererId shaderID, const std::string& name, const glm::mat4& matrix);
            static void setUniformVec4(RendererId shaderID, const std::string& name, const glm::vec4& vector);
            static void setUniformFloat(RendererId shaderID, const std::string& name, float value);
            static void setUniformInt(RendererId shaderID, const std::string& name, int value);

        private:
            static std::unique_ptr<RendererAPI> s_rendererAPI;
    };

}
