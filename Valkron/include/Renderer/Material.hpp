#pragma once

#include "Core/Core.hpp"
#include "Renderer/PipelineState.hpp"
#include "Renderer/Shader.hpp"
#include "Renderer/Texture.hpp"
#include "Asset/AssetHandle.hpp"

#include "glm/glm.hpp"

#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Valkron {

    using UniformValue = std::variant<float, int, glm::vec2, glm::vec3, glm::vec4, glm::mat4>;

    class VALKRON_API Material {
        public:
            Material() = default;
            explicit Material(AssetHandle<Shader> shader);

            void setShader(AssetHandle<Shader> shader);
            AssetHandle<Shader> getShader() const { return m_shader; }

            void setPipelineState(const PipelineState& state);
            const PipelineState& getPipelineState() const { return m_pipelineState; }

            void setFloat(const std::string& name, float value);
            void setInt(const std::string& name, int value);
            void setVec2(const std::string& name, const glm::vec2& value);
            void setVec3(const std::string& name, const glm::vec3& value);
            void setVec4(const std::string& name, const glm::vec4& value);
            void setMat4(const std::string& name, const glm::mat4& value);

            void setTexture(uint32_t slot, AssetHandle<Texture> texture);
            AssetHandle<Texture> getTexture(uint32_t slot) const;
            uint32_t getTextureCount() const { return static_cast<uint32_t>(m_textures.size()); }

            void bind();
            void unbind();

            uint64_t getSortKey() const;

        private:
            void applyPipelineState() const;

            AssetHandle<Shader> m_shader;
            PipelineState m_pipelineState;
            std::unordered_map<std::string, UniformValue> m_uniforms;
            std::vector<AssetHandle<Texture>> m_textures;
    };

}
