#include "Renderer/API/OpenGLRendererAPI.hpp"
#include "glad/gl.h"
#include "glm/gtc/type_ptr.hpp"

namespace Valkron {

    void OpenGLRendererAPI::init() {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }

    void OpenGLRendererAPI::setViewport(int x, int y, int width, int height) {
        glViewport(x, y, width, height);
    }

    void OpenGLRendererAPI::setClearColor(float red, float green, float blue, float alpha) {
        glClearColor(red, green, blue, alpha);
    }

    void OpenGLRendererAPI::clear(bool clearColor, bool clearDepth) {
        GLbitfield mask = 0;
        if (clearColor) {
            mask |= GL_COLOR_BUFFER_BIT;
        }
        if (clearDepth) {
            mask |= GL_DEPTH_BUFFER_BIT;
        }
        if (mask != 0) {
            glClear(mask);
        }
    }

    void OpenGLRendererAPI::useShader(RendererId shaderID) {
        glUseProgram(static_cast<GLuint>(shaderID));
    }

    void OpenGLRendererAPI::bindVertexArray(RendererId vaoID) {
        glBindVertexArray(static_cast<GLuint>(vaoID));
    }

    void OpenGLRendererAPI::bindTexture(RendererId textureID, uint32_t slot) {
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(textureID));
    }

    void OpenGLRendererAPI::drawIndexed(RendererId indexBufferID, uint32_t indexCount) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(indexBufferID));
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(indexCount), GL_UNSIGNED_INT, nullptr);
    }

    void OpenGLRendererAPI::setUniformMat4(RendererId shaderID, const std::string& name, const glm::mat4& matrix) {
        glUseProgram(static_cast<GLuint>(shaderID));
        GLint location = glGetUniformLocation(static_cast<GLuint>(shaderID), name.c_str());
        if (location >= 0) {
            glUniformMatrix4fv(location, 1, GL_FALSE, glm::value_ptr(matrix));
        }
    }

    void OpenGLRendererAPI::setUniformVec4(RendererId shaderID, const std::string& name, const glm::vec4& vector) {
        glUseProgram(static_cast<GLuint>(shaderID));
        GLint location = glGetUniformLocation(static_cast<GLuint>(shaderID), name.c_str());
        if (location >= 0) {
            glUniform4fv(location, 1, glm::value_ptr(vector));
        }
    }

    void OpenGLRendererAPI::setUniformFloat(RendererId shaderID, const std::string& name, float value) {
        glUseProgram(static_cast<GLuint>(shaderID));
        GLint location = glGetUniformLocation(static_cast<GLuint>(shaderID), name.c_str());
        if (location >= 0) {
            glUniform1f(location, value);
        }
    }

    void OpenGLRendererAPI::setUniformInt(RendererId shaderID, const std::string& name, int value) {
        glUseProgram(static_cast<GLuint>(shaderID));
        GLint location = glGetUniformLocation(static_cast<GLuint>(shaderID), name.c_str());
        if (location >= 0) {
            glUniform1i(location, value);
        }
    }

    void OpenGLRendererAPI::setDepthTest(bool enabled) {
        if (enabled) {
            glEnable(GL_DEPTH_TEST);
        } else {
            glDisable(GL_DEPTH_TEST);
        }
    }

}
