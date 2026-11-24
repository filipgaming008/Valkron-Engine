#include "Renderer/Shader.hpp"

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"
#include "glad/gl.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace Valkron {

    Shader::Shader(const std::string& vertexPath, const std::string& fragmentPath) {
        const std::string vertexSource = readFile(vertexPath);
        const std::string fragmentSource = readFile(fragmentPath);

        VALKRON_CORE_ASSERT(!vertexSource.empty(), "Vertex shader source is empty");
        VALKRON_CORE_ASSERT(!fragmentSource.empty(), "Fragment shader source is empty");

        RendererId vertexShader = compileShader(static_cast<RendererId>(GL_VERTEX_SHADER), vertexSource);
        RendererId fragmentShader = compileShader(static_cast<RendererId>(GL_FRAGMENT_SHADER), fragmentSource);

        m_programID = static_cast<RendererId>(glCreateProgram());
        VALKRON_CORE_ASSERT(m_programID != 0, "Failed to create shader program");
        glAttachShader(static_cast<GLuint>(m_programID), static_cast<GLuint>(vertexShader));
        glAttachShader(static_cast<GLuint>(m_programID), static_cast<GLuint>(fragmentShader));
        glLinkProgram(static_cast<GLuint>(m_programID));
        checkProgramLink(m_programID);

        glDeleteShader(static_cast<GLuint>(vertexShader));
        glDeleteShader(static_cast<GLuint>(fragmentShader));
    }

    Shader::~Shader() {
        if (m_programID != 0) {
            glDeleteProgram(static_cast<GLuint>(m_programID));
            m_programID = 0;
        }
    }

    void Shader::bind() const {
        VALKRON_CORE_ASSERT(m_programID != 0, "Attempted to bind invalid shader program");
        glUseProgram(static_cast<GLuint>(m_programID));
    }

    void Shader::unbind() const {
        glUseProgram(0);
    }

    void Shader::setInt(const std::string& name, int value) const {
        glUniform1i(getUniformLocation(name), value);
    }

    void Shader::setFloat(const std::string& name, float value) const {
        glUniform1f(getUniformLocation(name), value);
    }

    void Shader::setVec2(const std::string& name, const float* value) const {
        VALKRON_CORE_ASSERT(value != nullptr, "setVec2 requires non-null value pointer");
        glUniform2fv(getUniformLocation(name), 1, value);
    }

    void Shader::setVec3(const std::string& name, const float* value) const {
        VALKRON_CORE_ASSERT(value != nullptr, "setVec3 requires non-null value pointer");
        glUniform3fv(getUniformLocation(name), 1, value);
    }

    void Shader::setVec4(const std::string& name, const float* value) const {
        VALKRON_CORE_ASSERT(value != nullptr, "setVec4 requires non-null value pointer");
        glUniform4fv(getUniformLocation(name), 1, value);
    }

    void Shader::setMat3(const std::string& name, const float* value) const {
        VALKRON_CORE_ASSERT(value != nullptr, "setMat3 requires non-null value pointer");
        glUniformMatrix3fv(getUniformLocation(name), 1, GL_FALSE, value);
    }

    void Shader::setMat4(const std::string& name, const float* value) const {
        VALKRON_CORE_ASSERT(value != nullptr, "setMat4 requires non-null value pointer");
        glUniformMatrix4fv(getUniformLocation(name), 1, GL_FALSE, value);
    }

    std::string Shader::readFile(const std::string& filePath) {
        const std::filesystem::path resolvedPath = FileSystem::resolveExistingPath(filePath);
        std::ifstream file(resolvedPath, std::ios::in | std::ios::binary);
        if (!file.is_open()) {
            LOG_ERROR("Failed to open shader file: " + resolvedPath.string());
            return {};
        }

        std::ostringstream stream;
        stream << file.rdbuf();
        return stream.str();
    }

    RendererId Shader::compileShader(RendererId type, const std::string& source) {
        VALKRON_CORE_ASSERT(!source.empty(), "Cannot compile shader from empty source");
        GLuint shader = glCreateShader(static_cast<GLenum>(type));
        VALKRON_CORE_ASSERT(shader != 0, "Failed to create shader object");
        const char* sourceCStr = source.c_str();
        glShaderSource(shader, 1, &sourceCStr, nullptr);
        glCompileShader(shader);

        int success = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
        if (!success) {
            int logLength = 0;
            glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLength);
            std::vector<char> infoLog(static_cast<std::size_t>(logLength));
            glGetShaderInfoLog(shader, logLength, nullptr, infoLog.data());
            LOG_ERROR("Shader compilation failed: " + std::string(infoLog.begin(), infoLog.end()));
            glDeleteShader(shader);
            VALKRON_CORE_ASSERT(false, "Shader compilation failed");
        }

        return static_cast<RendererId>(shader);
    }

    void Shader::checkProgramLink(RendererId programID) {
        VALKRON_CORE_ASSERT(programID != 0, "Invalid shader program ID passed to link check");
        GLuint glProgram = static_cast<GLuint>(programID);
        int success = 0;
        glGetProgramiv(glProgram, GL_LINK_STATUS, &success);
        if (!success) {
            int logLength = 0;
            glGetProgramiv(glProgram, GL_INFO_LOG_LENGTH, &logLength);
            std::vector<char> infoLog(static_cast<std::size_t>(logLength));
            glGetProgramInfoLog(glProgram, logLength, nullptr, infoLog.data());
            LOG_ERROR("Shader program link failed: " + std::string(infoLog.begin(), infoLog.end()));
            VALKRON_CORE_ASSERT(false, "Shader program link failed");
        }
    }

    int Shader::getUniformLocation(const std::string& name) const {
        return glGetUniformLocation(static_cast<GLuint>(m_programID), name.c_str());
    }

}