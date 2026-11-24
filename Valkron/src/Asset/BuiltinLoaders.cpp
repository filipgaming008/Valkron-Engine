#include "Asset/BuiltinLoaders.hpp"
#include "Asset/AssetManager.hpp"
#include "Renderer/Shader.hpp"
#include "Renderer/Texture.hpp"
#include "Renderer/Mesh.hpp"
#include "Renderer/Material.hpp"
#include "Renderer/PipelineState.hpp"
#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>

namespace Valkron {

    namespace {

        std::shared_ptr<Shader> loadShaderFromBaseName(const std::string& id) {
            const std::string vertPath = id + ".vert";
            const std::string fragPath = id + ".frag";
            try {
                auto shader = std::make_shared<Shader>(vertPath, fragPath);
                return shader;
            } catch (...) {
                LOG_ERROR("Shader loader: exception while building '" + id + "'");
                return nullptr;
            }
        }

        std::shared_ptr<Texture> loadTextureFromPath(const std::string& id) {
            auto texture = std::make_shared<Texture>();
            if (!texture->loadTexture(id)) {
                return nullptr;
            }
            return texture;
        }

        std::shared_ptr<Mesh> loadMeshAuto(const std::string& id) {
            auto mesh = std::make_shared<Mesh>();
            if (!Mesh::loadFromFile(id, *mesh)) {
                return nullptr;
            }
            return mesh;
        }

        bool parseBool(const std::string& token, bool& out) {
            if (token == "true" || token == "1") { out = true; return true; }
            if (token == "false" || token == "0") { out = false; return true; }
            return false;
        }

        DepthFunc parseDepthFunc(const std::string& token) {
            if (token == "never")        return DepthFunc::Never;
            if (token == "less")         return DepthFunc::Less;
            if (token == "equal")        return DepthFunc::Equal;
            if (token == "lessequal")    return DepthFunc::LessEqual;
            if (token == "greater")      return DepthFunc::Greater;
            if (token == "notequal")     return DepthFunc::NotEqual;
            if (token == "greaterequal") return DepthFunc::GreaterEqual;
            if (token == "always")       return DepthFunc::Always;
            return DepthFunc::Less;
        }

        BlendMode parseBlendMode(const std::string& token) {
            if (token == "alpha")    return BlendMode::Alpha;
            if (token == "additive") return BlendMode::Additive;
            if (token == "multiply") return BlendMode::Multiply;
            return BlendMode::None;
        }

        CullMode parseCullMode(const std::string& token) {
            if (token == "front")        return CullMode::Front;
            if (token == "back")         return CullMode::Back;
            if (token == "frontandback") return CullMode::FrontAndBack;
            return CullMode::None;
        }

        std::string toLower(const std::string& s) {
            std::string result = s;
            std::transform(result.begin(), result.end(), result.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return result;
        }

        bool isJsonFile(const std::string& id) {
            const std::filesystem::path p(id);
            std::string ext = toLower(p.extension().string());
            return ext == ".json";
        }

        void applyJsonUniform(const nlohmann::json& j, const std::string& name, Material& material) {
            if (j.is_number_float()) {
                material.setFloat(name, j.get<float>());
            } else if (j.is_number_integer()) {
                material.setInt(name, j.get<int>());
            } else if (j.is_array()) {
                if (j.size() == 2) {
                    material.setVec2(name, glm::vec2(j[0].get<float>(), j[1].get<float>()));
                } else if (j.size() == 3) {
                    material.setVec3(name, glm::vec3(j[0].get<float>(), j[1].get<float>(), j[2].get<float>()));
                } else if (j.size() == 4) {
                    material.setVec4(name, glm::vec4(j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>()));
                } else if (j.size() == 16) {
                    glm::mat4 m(1.0f);
                    for (int col = 0; col < 4; ++col) {
                        for (int row = 0; row < 4; ++row) {
                            m[col][row] = j[col * 4 + row].get<float>();
                        }
                    }
                    material.setMat4(name, m);
                }
            }
        }

        std::shared_ptr<Material> loadMaterialFromJSON(const std::string& id) {
            const std::filesystem::path resolved = FileSystem::resolveExistingPath(id);
            std::ifstream file(resolved);
            if (!file.is_open()) {
                LOG_ERROR("Material loader (JSON): cannot open '" + resolved.string() + "'");
                return nullptr;
            }

            nlohmann::json j;
            try {
                file >> j;
            } catch (const nlohmann::json::parse_error& e) {
                LOG_ERROR("Material loader (JSON): parse error in '" + resolved.string() + "': " + e.what());
                return nullptr;
            }

            auto material = std::make_shared<Material>();
            PipelineState pipeline;
            bool pipelineDirty = false;

            if (j.contains("shader") && j["shader"].is_string()) {
                auto shader = AssetManager::instance().load<Shader>(j["shader"].get<std::string>());
                material->setShader(shader);
            }

            if (j.contains("depth_test") && j["depth_test"].is_boolean()) {
                pipeline.depthTest = j["depth_test"].get<bool>();
                pipelineDirty = true;
            }
            if (j.contains("depth_write") && j["depth_write"].is_boolean()) {
                pipeline.depthWrite = j["depth_write"].get<bool>();
                pipelineDirty = true;
            }
            if (j.contains("depth_func") && j["depth_func"].is_string()) {
                pipeline.depthFunc = parseDepthFunc(j["depth_func"].get<std::string>());
                pipelineDirty = true;
            }
            if (j.contains("blend") && j["blend"].is_string()) {
                pipeline.blendMode = parseBlendMode(j["blend"].get<std::string>());
                pipelineDirty = true;
            }
            if (j.contains("cull") && j["cull"].is_string()) {
                pipeline.cullMode = parseCullMode(j["cull"].get<std::string>());
                pipelineDirty = true;
            }

            if (j.contains("uniforms") && j["uniforms"].is_object()) {
                for (auto it = j["uniforms"].begin(); it != j["uniforms"].end(); ++it) {
                    applyJsonUniform(it.value(), it.key(), *material);
                }
            }

            if (j.contains("textures") && j["textures"].is_object()) {
                for (auto it = j["textures"].begin(); it != j["textures"].end(); ++it) {
                    if (it.value().is_string()) {
                        uint32_t slot = static_cast<uint32_t>(std::stoul(it.key()));
                        auto texture = AssetManager::instance().load<Texture>(it.value().get<std::string>());
                        material->setTexture(slot, texture);
                    }
                }
            }

            if (pipelineDirty) {
                material->setPipelineState(pipeline);
            }

            return material;
        }

        std::shared_ptr<Material> loadMaterialFromText(const std::string& id) {
            const std::filesystem::path resolved = FileSystem::resolveExistingPath(id);
            std::ifstream file(resolved);
            if (!file.is_open()) {
                LOG_ERROR("Material loader: cannot open '" + resolved.string() + "'");
                return nullptr;
            }

            auto material = std::make_shared<Material>();
            PipelineState pipeline;
            bool pipelineDirty = false;

            std::string line;
            while (std::getline(file, line)) {
                std::istringstream iss(line);
                std::string token;
                if (!(iss >> token) || token == "#") {
                    continue;
                }

                if (token == "shader") {
                    std::string shaderPath;
                    iss >> shaderPath;
                    auto shader = AssetManager::instance().load<Shader>(shaderPath);
                    material->setShader(shader);
                } else if (token == "depth_test") {
                    std::string val; iss >> val;
                    bool b = false;
                    if (parseBool(val, b)) { pipeline.depthTest = b; pipelineDirty = true; }
                } else if (token == "depth_write") {
                    std::string val; iss >> val;
                    bool b = false;
                    if (parseBool(val, b)) { pipeline.depthWrite = b; pipelineDirty = true; }
                } else if (token == "depth_func") {
                    std::string val; iss >> val;
                    pipeline.depthFunc = parseDepthFunc(val);
                    pipelineDirty = true;
                } else if (token == "blend") {
                    std::string val; iss >> val;
                    pipeline.blendMode = parseBlendMode(val);
                    pipelineDirty = true;
                } else if (token == "cull") {
                    std::string val; iss >> val;
                    pipeline.cullMode = parseCullMode(val);
                    pipelineDirty = true;
                } else if (token == "uniform") {
                    std::string name, type;
                    iss >> name >> type;
                    if (type == "float") {
                        float v = 0.0f; iss >> v;
                        material->setFloat(name, v);
                    } else if (type == "int") {
                        int v = 0; iss >> v;
                        material->setInt(name, v);
                    } else if (type == "vec2") {
                        float x = 0, y = 0; iss >> x >> y;
                        material->setVec2(name, glm::vec2(x, y));
                    } else if (type == "vec3") {
                        float x = 0, y = 0, z = 0; iss >> x >> y >> z;
                        material->setVec3(name, glm::vec3(x, y, z));
                    } else if (type == "vec4") {
                        float x = 0, y = 0, z = 0, w = 0; iss >> x >> y >> z >> w;
                        material->setVec4(name, glm::vec4(x, y, z, w));
                    } else if (type == "mat4") {
                        glm::mat4 m(1.0f);
                        for (int col = 0; col < 4; ++col) {
                            for (int row = 0; row < 4; ++row) {
                                float v = 0.0f; iss >> v;
                                m[col][row] = v;
                            }
                        }
                        material->setMat4(name, m);
                    }
                } else if (token == "texture") {
                    uint32_t slot = 0;
                    std::string texPath;
                    iss >> slot >> texPath;
                    auto texture = AssetManager::instance().load<Texture>(texPath);
                    material->setTexture(slot, texture);
                }
            }

            if (pipelineDirty) {
                material->setPipelineState(pipeline);
            }

            return material;
        }

        std::shared_ptr<Material> loadMaterialFromFile(const std::string& id) {
            if (isJsonFile(id)) {
                return loadMaterialFromJSON(id);
            }
            return loadMaterialFromText(id);
        }

    }

    void registerBuiltinAssetLoaders(AssetManager& manager) {
        manager.registerLoader<Shader>(&loadShaderFromBaseName);
        manager.registerLoader<Texture>(&loadTextureFromPath);
        manager.registerLoader<Mesh>(&loadMeshAuto);
        manager.registerLoader<Material>(&loadMaterialFromFile);
    }

}
