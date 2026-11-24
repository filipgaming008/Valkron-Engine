#include "Renderer/Mesh.hpp"
#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"

#include "cgltf.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace Valkron {

    namespace {

        std::string toLowerExt(const std::filesystem::path& p) {
            std::string ext = p.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return ext;
        }

    }

    bool Mesh::loadFromFile(const std::string& path, Mesh& outMesh) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(path);
        const std::string ext = toLowerExt(resolved);

        if (ext == ".obj") {
            return loadFromOBJ(path, outMesh);
        } else if (ext == ".gltf" || ext == ".glb") {
            return loadFromGLTF(path, outMesh);
        } else if (ext == ".ply") {
            return loadFromPLY(path, outMesh);
        } else if (ext == ".stl") {
            return loadFromSTL(path, outMesh);
        } else if (ext == ".fbx") {
            return loadFromFBX(path, outMesh);
        }

        LOG_ERROR("Mesh::loadFromFile: unsupported format '" + ext + "' for '" + path + "'");
        return false;
    }

    bool Mesh::loadFromOBJ(const std::string& path, Mesh& outMesh) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(path);
        std::ifstream file(resolved);
        if (!file.is_open()) {
            LOG_ERROR("Mesh::loadFromOBJ: cannot open '" + resolved.string() + "'");
            return false;
        }

        std::vector<float> positions;
        std::vector<float> normals;
        std::vector<float> uvs;
        std::vector<Vertex> vertices;
        std::vector<unsigned int> indices;

        std::string line;
        while (std::getline(file, line)) {
            std::istringstream iss(line);
            std::string token;
            if (!(iss >> token)) {
                continue;
            }
            if (token == "#") {
                continue;
            }
            if (token == "v") {
                float x = 0, y = 0, z = 0;
                iss >> x >> y >> z;
                positions.push_back(x);
                positions.push_back(y);
                positions.push_back(z);
            } else if (token == "vn") {
                float x = 0, y = 0, z = 0;
                iss >> x >> y >> z;
                normals.push_back(x);
                normals.push_back(y);
                normals.push_back(z);
            } else if (token == "vt") {
                float u = 0, v = 0;
                iss >> u >> v;
                uvs.push_back(u);
                uvs.push_back(v);
            } else if (token == "f") {
                std::vector<std::tuple<int, int, int>> faceVerts;
                std::string vertToken;
                while (iss >> vertToken) {
                    int posIdx = 0, uvIdx = 0, normIdx = 0;
                    int seen = 0;
                    std::istringstream viss(vertToken);
                    std::string part;
                    while (std::getline(viss, part, '/')) {
                        if (seen == 0 && !part.empty()) posIdx = std::stoi(part);
                        else if (seen == 1 && !part.empty()) uvIdx = std::stoi(part);
                        else if (seen == 2 && !part.empty()) normIdx = std::stoi(part);
                        ++seen;
                    }
                    if (posIdx < 0) {
                        posIdx = static_cast<int>(positions.size() / 3) + posIdx + 1;
                    }
                    if (normIdx < 0) {
                        normIdx = static_cast<int>(normals.size() / 3) + normIdx + 1;
                    }
                    faceVerts.emplace_back(posIdx, uvIdx, normIdx);
                }

                if (faceVerts.size() < 3) {
                    continue;
                }

                for (std::size_t i = 1; i + 1 < faceVerts.size(); ++i) {
                    const std::tuple<int, int, int> tri[3] = {
                        faceVerts[0], faceVerts[i], faceVerts[i + 1]
                    };
                    for (const auto& [posIdx, uvIdx, normIdx] : tri) {
                        Vertex vertex;
                        if (posIdx >= 1) {
                            const int base = (posIdx - 1) * 3;
                            vertex.position[0] = positions[base];
                            vertex.position[1] = positions[base + 1];
                            vertex.position[2] = positions[base + 2];
                        }
                        if (normIdx >= 1) {
                            const int base = (normIdx - 1) * 3;
                            vertex.normal[0] = normals[base];
                            vertex.normal[1] = normals[base + 1];
                            vertex.normal[2] = normals[base + 2];
                        }
                        if (uvIdx >= 1) {
                            const int base = (uvIdx - 1) * 2;
                            vertex.uv[0] = uvs[base];
                            vertex.uv[1] = uvs[base + 1];
                        }
                        const unsigned int index = static_cast<unsigned int>(vertices.size());
                        vertices.push_back(vertex);
                        indices.push_back(index);
                    }
                }
            }
        }

        outMesh.setVertices(std::move(vertices));
        outMesh.setIndices(std::move(indices));
        return true;
    }

    bool Mesh::loadFromGLTF(const std::string& path, Mesh& outMesh) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(path);

        cgltf_options options;
        std::memset(&options, 0, sizeof(options));

        cgltf_data* data = nullptr;
        cgltf_result result = cgltf_parse_file(&options, resolved.string().c_str(), &data);
        if (result != cgltf_result_success) {
            LOG_ERROR("Mesh::loadFromGLTF: failed to parse '" + resolved.string() + "' (cgltf error " + std::to_string(result) + ")");
            return false;
        }

        result = cgltf_load_buffers(&options, data, resolved.parent_path().string().c_str());
        if (result != cgltf_result_success) {
            LOG_ERROR("Mesh::loadFromGLTF: failed to load buffers for '" + resolved.string() + "'");
            cgltf_free(data);
            return false;
        }

        std::vector<Vertex> vertices;
        std::vector<unsigned int> indices;

        for (cgltf_size m = 0; m < data->meshes_count; ++m) {
            const cgltf_mesh& mesh = data->meshes[m];

            for (cgltf_size p = 0; p < mesh.primitives_count; ++p) {
                const cgltf_primitive& prim = mesh.primitives[p];
                unsigned int vertexOffset = static_cast<unsigned int>(vertices.size());

                const float* posData = nullptr;
                const float* normData = nullptr;
                const float* uvData = nullptr;
                cgltf_size posCount = 0, normCount = 0, uvCount = 0;
                cgltf_size posStride = 0, normStride = 0, uvStride = 0;

                for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
                    const cgltf_attribute& attr = prim.attributes[a];
                    const cgltf_accessor* accessor = attr.data;
                    const cgltf_buffer_view* view = accessor->buffer_view;
                    const char* bufferData = view ? static_cast<const char*>(view->buffer->data) : nullptr;
                    const char* basePtr = bufferData ? bufferData + view->offset : nullptr;

                    if (attr.type == cgltf_attribute_type_position) {
                        posData = reinterpret_cast<const float*>(basePtr + accessor->offset);
                        posCount = accessor->count;
                        posStride = accessor->stride / sizeof(float);
                        if (posStride == 0) posStride = 3;
                    } else if (attr.type == cgltf_attribute_type_normal) {
                        normData = reinterpret_cast<const float*>(basePtr + accessor->offset);
                        normCount = accessor->count;
                        normStride = accessor->stride / sizeof(float);
                        if (normStride == 0) normStride = 3;
                    } else if (attr.type == cgltf_attribute_type_texcoord) {
                        uvData = reinterpret_cast<const float*>(basePtr + accessor->offset);
                        uvCount = accessor->count;
                        uvStride = accessor->stride / sizeof(float);
                        if (uvStride == 0) uvStride = 2;
                    }
                }

                if (!posData || posCount == 0) {
                    LOG_WARN("Mesh::loadFromGLTF: primitive has no position data, skipping");
                    continue;
                }

                for (cgltf_size v = 0; v < posCount; ++v) {
                    Vertex vertex;
                    vertex.position[0] = posData[v * posStride];
                    vertex.position[1] = posData[v * posStride + 1];
                    vertex.position[2] = posData[v * posStride + 2];

                    if (normData && v < normCount) {
                        vertex.normal[0] = normData[v * normStride];
                        vertex.normal[1] = normData[v * normStride + 1];
                        vertex.normal[2] = normData[v * normStride + 2];
                    }

                    if (uvData && v < uvCount) {
                        vertex.uv[0] = uvData[v * uvStride];
                        vertex.uv[1] = uvData[v * uvStride + 1];
                    }

                    vertices.push_back(vertex);
                }

                if (prim.indices) {
                    const cgltf_accessor* idxAccessor = prim.indices;
                    const cgltf_buffer_view* idxView = idxAccessor->buffer_view;
                    const char* idxBuffer = static_cast<const char*>(idxView->buffer->data);
                    const char* idxBase = idxBuffer + idxView->offset + idxAccessor->offset;

                    for (cgltf_size i = 0; i < idxAccessor->count; ++i) {
                        unsigned int idx = 0;
                        if (idxAccessor->component_type == cgltf_component_type_r_8u) {
                            idx = static_cast<unsigned int>(reinterpret_cast<const uint8_t*>(idxBase)[i]);
                        } else if (idxAccessor->component_type == cgltf_component_type_r_16u) {
                            idx = static_cast<unsigned int>(reinterpret_cast<const uint16_t*>(idxBase)[i]);
                        } else if (idxAccessor->component_type == cgltf_component_type_r_32u) {
                            idx = reinterpret_cast<const uint32_t*>(idxBase)[i];
                        }
                        indices.push_back(vertexOffset + idx);
                    }
                } else {
                    for (cgltf_size i = 0; i < posCount; ++i) {
                        indices.push_back(vertexOffset + static_cast<unsigned int>(i));
                    }
                }
            }
        }

        cgltf_free(data);

        if (vertices.empty()) {
            LOG_ERROR("Mesh::loadFromGLTF: no geometry found in '" + resolved.string() + "'");
            return false;
        }

        outMesh.setVertices(std::move(vertices));
        outMesh.setIndices(std::move(indices));
        return true;
    }

    bool Mesh::loadFromPLY(const std::string& path, Mesh& outMesh) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(path);
        std::ifstream file(resolved, std::ios::binary);
        if (!file.is_open()) {
            LOG_ERROR("Mesh::loadFromPLY: cannot open '" + resolved.string() + "'");
            return false;
        }

        std::string line;
        bool isASCII = false;
        unsigned int vertexCount = 0;
        unsigned int faceCount = 0;

        bool hasNormal = false;
        bool hasUV = false;
        bool hasColor = false;

        while (std::getline(file, line)) {
            std::istringstream iss(line);
            std::string token;
            iss >> token;

            if (token == "format") {
                std::string fmt;
                iss >> fmt;
                isASCII = (fmt == "ascii");
            } else if (token == "element") {
                std::string elem;
                iss >> elem;
                if (elem == "vertex") {
                    iss >> vertexCount;
                } else if (elem == "face") {
                    iss >> faceCount;
                }
            } else if (token == "property") {
                std::string type, name;
                iss >> type >> name;
                if (name == "nx" || name == "normal_x") hasNormal = true;
                if (name == "s" || name == "u") hasUV = true;
                if (name == "red" || name == "r") hasColor = true;
            } else if (token == "end_header") {
                break;
            }
        }

        if (vertexCount == 0) {
            LOG_ERROR("Mesh::loadFromPLY: no vertices in '" + resolved.string() + "'");
            return false;
        }

        std::vector<Vertex> vertices;
        std::vector<unsigned int> indices;
        vertices.reserve(vertexCount);

        if (isASCII) {
            for (unsigned int i = 0; i < vertexCount; ++i) {
                std::getline(file, line);
                std::istringstream iss(line);
                Vertex v;
                iss >> v.position[0] >> v.position[1] >> v.position[2];
                if (hasNormal) iss >> v.normal[0] >> v.normal[1] >> v.normal[2];
                if (hasUV) iss >> v.uv[0] >> v.uv[1];
                if (hasColor) iss >> v.color[0] >> v.color[1] >> v.color[2] >> v.color[3];
                vertices.push_back(v);
            }

            for (unsigned int i = 0; i < faceCount; ++i) {
                std::getline(file, line);
                std::istringstream iss(line);
                unsigned int count;
                iss >> count;
                if (count < 3) continue;
                std::vector<unsigned int> faceIndices(count);
                for (unsigned int j = 0; j < count; ++j) {
                    iss >> faceIndices[j];
                }
                for (unsigned int j = 1; j + 1 < count; ++j) {
                    indices.push_back(faceIndices[0]);
                    indices.push_back(faceIndices[j]);
                    indices.push_back(faceIndices[j + 1]);
                }
            }
        } else {
            for (unsigned int i = 0; i < vertexCount; ++i) {
                Vertex v;
                file.read(reinterpret_cast<char*>(v.position), sizeof(float) * 3);
                if (hasNormal) file.read(reinterpret_cast<char*>(v.normal), sizeof(float) * 3);
                if (hasUV) file.read(reinterpret_cast<char*>(v.uv), sizeof(float) * 2);
                if (hasColor) {
                    unsigned char rgba[4];
                    file.read(reinterpret_cast<char*>(rgba), 4);
                    v.color[0] = rgba[0] / 255.0f;
                    v.color[1] = rgba[1] / 255.0f;
                    v.color[2] = rgba[2] / 255.0f;
                    v.color[3] = rgba[3] / 255.0f;
                }
                vertices.push_back(v);
            }

            for (unsigned int i = 0; i < faceCount; ++i) {
                unsigned char count;
                file.read(reinterpret_cast<char*>(&count), 1);
                std::vector<unsigned int> faceIndices(count);
                for (unsigned int j = 0; j < count; ++j) {
                    unsigned int idx;
                    file.read(reinterpret_cast<char*>(&idx), sizeof(unsigned int));
                    faceIndices[j] = idx;
                }
                for (unsigned int j = 1; j + 1 < count; ++j) {
                    indices.push_back(faceIndices[0]);
                    indices.push_back(faceIndices[j]);
                    indices.push_back(faceIndices[j + 1]);
                }
            }
        }

        outMesh.setVertices(std::move(vertices));
        outMesh.setIndices(std::move(indices));
        return true;
    }

    bool Mesh::loadFromSTL(const std::string& path, Mesh& outMesh) {
        const std::filesystem::path resolved = FileSystem::resolveExistingPath(path);
        std::ifstream file(resolved, std::ios::binary);
        if (!file.is_open()) {
            LOG_ERROR("Mesh::loadFromSTL: cannot open '" + resolved.string() + "'");
            return false;
        }

        char header[80];
        file.read(header, 80);

        uint32_t triangleCount = 0;
        file.read(reinterpret_cast<char*>(&triangleCount), sizeof(uint32_t));

        char firstLine[6];
        file.read(firstLine, 5);
        firstLine[5] = '\0';
        file.seekg(75, std::ios::cur);

        bool isASCII = (triangleCount == 0 && std::string(firstLine).find("solid") != std::string::npos);

        std::vector<Vertex> vertices;
        std::vector<unsigned int> indices;

        if (isASCII) {
            file.clear();
            file.seekg(0);
            std::string line;
            while (std::getline(file, line)) {
                std::istringstream iss(line);
                std::string token;
                iss >> token;
                if (token == "vertex") {
                    Vertex v;
                    iss >> v.position[0] >> v.position[1] >> v.position[2];
                    vertices.push_back(v);
                }
            }
            for (unsigned int i = 0; i + 2 < vertices.size(); i += 3) {
                indices.push_back(i);
                indices.push_back(i + 1);
                indices.push_back(i + 2);
            }
        } else {
            file.clear();
            file.seekg(80, std::ios::beg);
            file.read(reinterpret_cast<char*>(&triangleCount), sizeof(uint32_t));

            for (uint32_t t = 0; t < triangleCount; ++t) {
                float normal[3];
                file.read(reinterpret_cast<char*>(normal), sizeof(float) * 3);

                Vertex v[3];
                for (int i = 0; i < 3; ++i) {
                    file.read(reinterpret_cast<char*>(v[i].position), sizeof(float) * 3);
                    v[i].normal[0] = normal[0];
                    v[i].normal[1] = normal[1];
                    v[i].normal[2] = normal[2];
                }

                uint16_t attr;
                file.read(reinterpret_cast<char*>(&attr), sizeof(uint16_t));

                unsigned int base = static_cast<unsigned int>(vertices.size());
                vertices.push_back(v[0]);
                vertices.push_back(v[1]);
                vertices.push_back(v[2]);
                indices.push_back(base);
                indices.push_back(base + 1);
                indices.push_back(base + 2);
            }
        }

        if (vertices.empty()) {
            LOG_ERROR("Mesh::loadFromSTL: no geometry found in '" + resolved.string() + "'");
            return false;
        }

        outMesh.setVertices(std::move(vertices));
        outMesh.setIndices(std::move(indices));
        return true;
    }

    bool Mesh::loadFromFBX(const std::string& path, Mesh& outMesh) {
        LOG_ERROR("Mesh::loadFromFBX: FBX support requires the Assimp library. "
                  "Please add Assimp as a submodule at Valkron/vendor/assimp and rebuild. "
                  "File: '" + path + "'");
        return false;
    }

}
