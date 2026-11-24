#pragma once

#include "Renderer/API/RendererAPI.hpp"

namespace Valkron {

    class VALKRON_API OpenGLRendererAPI : public RendererAPI {
        public:
            void init() override;
            void setViewport(int x, int y, int width, int height) override;
            void setClearColor(float red, float green, float blue, float alpha) override;
            void clear(bool clearColor = true, bool clearDepth = true) override;

            void useShader(RendererId shaderID) override;
            void bindVertexArray(RendererId vaoID) override;
            void bindTexture(RendererId textureID, uint32_t slot = 0) override;
            void drawIndexed(RendererId indexBufferID, uint32_t indexCount) override;

            void setUniformMat4(RendererId shaderID, const std::string& name, const glm::mat4& matrix) override;
            void setUniformVec4(RendererId shaderID, const std::string& name, const glm::vec4& vector) override;
            void setUniformFloat(RendererId shaderID, const std::string& name, float value) override;
            void setUniformInt(RendererId shaderID, const std::string& name, int value) override;

            void setDepthTest(bool enabled) override;
    };

}
