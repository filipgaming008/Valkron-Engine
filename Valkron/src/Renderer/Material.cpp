#include "Renderer/Material.hpp"
#include "Renderer/RenderCommand.hpp"
#include "Core/Log.hpp"
#include "glad/gl.h"

namespace Valkron {

    Material::Material(AssetHandle<Shader> shader)
        : m_shader(std::move(shader)) {}

    void Material::setShader(AssetHandle<Shader> shader) {
        m_shader = std::move(shader);
    }

    void Material::setPipelineState(const PipelineState& state) {
        m_pipelineState = state;
    }

    void Material::setFloat(const std::string& name, float value) {
        m_uniforms[name] = value;
    }

    void Material::setInt(const std::string& name, int value) {
        m_uniforms[name] = value;
    }

    void Material::setVec2(const std::string& name, const glm::vec2& value) {
        m_uniforms[name] = value;
    }

    void Material::setVec3(const std::string& name, const glm::vec3& value) {
        m_uniforms[name] = value;
    }

    void Material::setVec4(const std::string& name, const glm::vec4& value) {
        m_uniforms[name] = value;
    }

    void Material::setMat4(const std::string& name, const glm::mat4& value) {
        m_uniforms[name] = value;
    }

    void Material::setTexture(uint32_t slot, AssetHandle<Texture> texture) {
        if (slot >= m_textures.size()) {
            m_textures.resize(slot + 1);
        }
        m_textures[slot] = std::move(texture);
    }

    AssetHandle<Texture> Material::getTexture(uint32_t slot) const {
        if (slot >= m_textures.size()) {
            return AssetHandle<Texture>();
        }
        return m_textures[slot];
    }

    void Material::applyPipelineState() const {
        if (m_pipelineState.depthTest) {
            glEnable(GL_DEPTH_TEST);
            glDepthMask(m_pipelineState.depthWrite ? GL_TRUE : GL_FALSE);

            GLenum depthFuncGl = GL_LESS;
            switch (m_pipelineState.depthFunc) {
                case DepthFunc::Never:        depthFuncGl = GL_NEVER;    break;
                case DepthFunc::Less:         depthFuncGl = GL_LESS;     break;
                case DepthFunc::Equal:        depthFuncGl = GL_EQUAL;    break;
                case DepthFunc::LessEqual:    depthFuncGl = GL_LEQUAL;   break;
                case DepthFunc::Greater:      depthFuncGl = GL_GREATER;  break;
                case DepthFunc::NotEqual:     depthFuncGl = GL_NOTEQUAL; break;
                case DepthFunc::GreaterEqual: depthFuncGl = GL_GEQUAL;   break;
                case DepthFunc::Always:       depthFuncGl = GL_ALWAYS;   break;
            }
            glDepthFunc(depthFuncGl);
        } else {
            glDisable(GL_DEPTH_TEST);
        }

        if (m_pipelineState.blendMode != BlendMode::None) {
            glEnable(GL_BLEND);
            switch (m_pipelineState.blendMode) {
                case BlendMode::Alpha:
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                    break;
                case BlendMode::Additive:
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
                    break;
                case BlendMode::Multiply:
                    glBlendFunc(GL_DST_COLOR, GL_ZERO);
                    break;
                default:
                    break;
            }
        } else {
            glDisable(GL_BLEND);
        }

        if (m_pipelineState.cullMode != CullMode::None) {
            glEnable(GL_CULL_FACE);
            switch (m_pipelineState.cullMode) {
                case CullMode::Front:         glCullFace(GL_FRONT);          break;
                case CullMode::Back:          glCullFace(GL_BACK);           break;
                case CullMode::FrontAndBack:  glCullFace(GL_FRONT_AND_BACK); break;
                default: break;
            }
        } else {
            glDisable(GL_CULL_FACE);
        }
    }

    void Material::bind() {
        if (!m_shader || !m_shader.valid()) {
            return;
        }

        applyPipelineState();

        Shader& shader = *m_shader;
        shader.bind();

        for (const auto& [name, value] : m_uniforms) {
            std::visit([&](auto&& arg) {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, float>) {
                    shader.setFloat(name, arg);
                } else if constexpr (std::is_same_v<T, int>) {
                    shader.setInt(name, arg);
                } else if constexpr (std::is_same_v<T, glm::vec2>) {
                    shader.setVec2(name, &arg.x);
                } else if constexpr (std::is_same_v<T, glm::vec3>) {
                    shader.setVec3(name, &arg.x);
                } else if constexpr (std::is_same_v<T, glm::vec4>) {
                    shader.setVec4(name, &arg.x);
                } else if constexpr (std::is_same_v<T, glm::mat4>) {
                    shader.setMat4(name, &arg[0][0]);
                }
            }, value);
        }

        for (uint32_t slot = 0; slot < m_textures.size(); ++slot) {
            if (m_textures[slot] && m_textures[slot].valid()) {
                m_textures[slot]->bind(slot);
            }
        }
    }

    void Material::unbind() {
        if (m_shader && m_shader.valid()) {
            m_shader->unbind();
        }
    }

    uint64_t Material::getSortKey() const {
        uint64_t key = 0;
        if (m_shader && m_shader.valid()) {
            key = static_cast<uint64_t>(m_shader->getProgramID());
        }
        key = (key << 11) | (m_pipelineState.hash() & 0x7FF);
        return key;
    }

}
