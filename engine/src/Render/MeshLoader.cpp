#include "vlk/Render/MeshLoader.hpp"

#include "vlk/Render/Mesh.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"

#include <cgltf.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace vlk {

namespace {

// -- Shared helpers ------------------------------------------------------------

/// Accepts absolute paths and cwd-relative paths as-is; anything else
/// resolves against the asset base.
std::filesystem::path resolveAssetPath(std::string_view path) {
    const std::filesystem::path candidate(path);
    if (candidate.is_absolute() || fs::fileExists(fs::normalized(path)))
        return candidate;
    return fs::Paths::assetPath(path);
}

/// Computes per-vertex normals from the indexed triangle list (CCW winding
/// assumed, matching the engine's generators). Degenerate faces contribute
/// nothing; zero-length results fall back to +Y.
void computeNormals(MeshData& mesh) {
    std::vector<glm::vec3> accumulated(mesh.vertices.size(), glm::vec3(0.0f));
    const size_t triangleCount = mesh.indices.size() / 3;
    for (size_t t = 0; t < triangleCount; ++t) {
        const uint32_t ia = mesh.indices[t * 3 + 0];
        const uint32_t ib = mesh.indices[t * 3 + 1];
        const uint32_t ic = mesh.indices[t * 3 + 2];
        if (ia >= mesh.vertices.size() || ib >= mesh.vertices.size() ||
            ic >= mesh.vertices.size())
            continue;
        const glm::vec3 a = mesh.vertices[ia].position;
        const glm::vec3 b = mesh.vertices[ib].position;
        const glm::vec3 c = mesh.vertices[ic].position;
        const glm::vec3 faceNormal = glm::cross(b - a, c - a);
        accumulated[ia] += faceNormal;
        accumulated[ib] += faceNormal;
        accumulated[ic] += faceNormal;
    }
    for (size_t v = 0; v < mesh.vertices.size(); ++v) {
        glm::vec3& normal = accumulated[v];
        const float lengthSq = glm::dot(normal, normal);
        mesh.vertices[v].normal =
            lengthSq > 1e-12f ? normal / std::sqrt(lengthSq) : glm::vec3(0.0f, 1.0f, 0.0f);
    }
}

// -- glTF (cgltf) ----------------------------------------------------------------

/// Finds an attribute of `type` (and optional second-level index, e.g.
/// TEXCOORD_1) inside a primitive.
const cgltf_accessor* findAttribute(const cgltf_primitive& primitive,
                                    cgltf_attribute_type type, cgltf_int index = 0) {
    for (cgltf_size a = 0; a < primitive.attributes_count; ++a) {
        const cgltf_attribute& attribute = primitive.attributes[a];
        if (attribute.type == type && (type != cgltf_attribute_type_texcoord ||
                                       attribute.index == index))
            return attribute.data;
    }
    return nullptr;
}

bool readVec3(const cgltf_accessor* accessor, cgltf_size element, glm::vec3& out) {
    cgltf_float values[3] = {0.0f, 0.0f, 0.0f};
    if (!cgltf_accessor_read_float(accessor, element, values, 3))
        return false;
    out = glm::vec3(static_cast<float>(values[0]), static_cast<float>(values[1]),
                    static_cast<float>(values[2]));
    return true;
}

bool readVec2(const cgltf_accessor* accessor, cgltf_size element, glm::vec2& out) {
    cgltf_float values[2] = {0.0f, 0.0f};
    if (!cgltf_accessor_read_float(accessor, element, values, 2))
        return false;
    out = glm::vec2(static_cast<float>(values[0]), static_cast<float>(values[1]));
    return true;
}

MeshData loadGltf(const std::filesystem::path& path) {
    const std::string pathText = path.string();

    cgltf_options options{};
    cgltf_data* gltf = nullptr;
    cgltf_result result = cgltf_parse_file(&options, pathText.c_str(), &gltf);
    if (result != cgltf_result_success) {
        VLK_LOG_ERROR("MeshLoader: cgltf_parse_file failed for '{}' (result {})", pathText,
                      static_cast<int>(result));
        return {};
    }

    result = cgltf_load_buffers(&options, gltf, pathText.c_str());
    if (result != cgltf_result_success) {
        VLK_LOG_ERROR("MeshLoader: cgltf_load_buffers failed for '{}' (result {})", pathText,
                      static_cast<int>(result));
        cgltf_free(gltf);
        return {};
    }

    MeshData out;
    cgltf_size totalVertices = 0;
    cgltf_size totalIndices = 0;
    for (cgltf_size m = 0; m < gltf->meshes_count; ++m) {
        for (cgltf_size p = 0; p < gltf->meshes[m].primitives_count; ++p) {
            const cgltf_primitive& primitive = gltf->meshes[m].primitives[p];
            if (primitive.type != cgltf_primitive_type_triangles) {
                VLK_LOG_WARN("MeshLoader: '{}': skipping non-triangle glTF primitive "
                             "(points/lines/tristrips are not supported)",
                             pathText);
                continue;
            }
            const cgltf_accessor* positions = findAttribute(primitive, cgltf_attribute_type_position);
            if (positions == nullptr) {
                VLK_LOG_WARN("MeshLoader: '{}': glTF primitive without POSITION; skipping",
                             pathText);
                continue;
            }
            totalVertices += static_cast<cgltf_size>(positions->count);
            totalIndices += primitive.indices ? static_cast<cgltf_size>(primitive.indices->count)
                                              : static_cast<cgltf_size>(positions->count);
        }
    }
    out.vertices.reserve(static_cast<size_t>(totalVertices));
    out.indices.reserve(static_cast<size_t>(totalIndices));

    // All primitives of all meshes merge into one MeshData (document-level
    // meshes only: node transforms/instances are not applied — the engine
    // positions meshes through nodes).
    for (cgltf_size m = 0; m < gltf->meshes_count; ++m) {
        for (cgltf_size p = 0; p < gltf->meshes[m].primitives_count; ++p) {
            const cgltf_primitive& primitive = gltf->meshes[m].primitives[p];
            if (primitive.type != cgltf_primitive_type_triangles)
                continue;
            const cgltf_accessor* positions = findAttribute(primitive, cgltf_attribute_type_position);
            if (positions == nullptr)
                continue;
            const cgltf_accessor* normals = findAttribute(primitive, cgltf_attribute_type_normal);
            const cgltf_accessor* texcoords =
                findAttribute(primitive, cgltf_attribute_type_texcoord, /*index=*/0);

            const bool hasNormals = normals != nullptr && normals->count == positions->count;
            const bool hasTexcoords = texcoords != nullptr && texcoords->count == positions->count;
            if (!hasNormals || !hasTexcoords) {
                VLK_LOG_WARN("MeshLoader: '{}': glTF primitive is missing {}",
                             pathText, !hasNormals ? "NORMAL (computed from triangles)"
                                                   : "TEXCOORD_0 (zeros used)");
            }

            const size_t vertexBase = out.vertices.size();
            out.vertices.resize(vertexBase + static_cast<size_t>(positions->count));
            for (cgltf_size v = 0; v < positions->count; ++v) {
                Vertex& vertex = out.vertices[vertexBase + static_cast<size_t>(v)];
                readVec3(positions, v, vertex.position);
                if (hasNormals)
                    readVec3(normals, v, vertex.normal);
                else
                    vertex.normal = glm::vec3(0.0f);
                if (hasTexcoords)
                    readVec2(texcoords, v, vertex.uv);
                else
                    vertex.uv = glm::vec2(0.0f);
            }

            if (primitive.indices != nullptr) {
                const size_t indexBase = out.indices.size();
                out.indices.resize(indexBase + static_cast<size_t>(primitive.indices->count));
                for (cgltf_size i = 0; i < primitive.indices->count; ++i)
                    out.indices[indexBase + static_cast<size_t>(i)] =
                        static_cast<uint32_t>(vertexBase + cgltf_accessor_read_index(
                                                                 primitive.indices, i));
            } else {
                for (cgltf_size i = 0; i < positions->count; ++i)
                    out.indices.push_back(static_cast<uint32_t>(vertexBase + i));
            }
        }
    }

    cgltf_free(gltf);

    if (!out.vertices.empty() && !out.indices.empty())
        return out;
    VLK_LOG_ERROR("MeshLoader: '{}' produced no geometry", pathText);
    return {};
}

// -- OBJ --------------------------------------------------------------------------

/// Splits an OBJ face token ("v", "v/vt", "v//vn", "v/vt/vn") into its
/// 1-based/relative indices; missing slots come back as 0.
std::array<int, 3> parseObjFaceToken(std::string_view token) {
    std::array<int, 3> out{0, 0, 0};
    int slot = 0;
    size_t start = 0;
    for (size_t i = 0; i <= token.size(); ++i) {
        if (i == token.size() || token[i] == '/') {
            if (slot < 3 && i > start)
                out[slot] = std::atoi(std::string(token.substr(start, i - start)).c_str());
            ++slot;
            start = i + 1;
            if (i < token.size() && token[i] == '/' && (start < token.size() && token[start] == '/'))
                ++start; // skip the second slash of v//vn
        }
    }
    return out;
}

/// Resolves an OBJ index (1-based, negative = relative to the end).
size_t resolveObjIndex(int raw, size_t count) {
    if (count == 0)
        return SIZE_MAX;
    if (raw > 0)
        return static_cast<size_t>(raw - 1) < count ? static_cast<size_t>(raw - 1) : SIZE_MAX;
    if (raw < 0) {
        const size_t relative = count - static_cast<size_t>(-raw);
        return relative < count ? relative : SIZE_MAX;
    }
    return SIZE_MAX;
}

MeshData loadObj(const std::filesystem::path& path) {
    std::string text;
    if (!fs::readFileText(path.string(), text)) {
        VLK_LOG_ERROR("MeshLoader: cannot read OBJ '{}'", path.string());
        return {};
    }

    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    std::vector<glm::vec2> texcoords;
    struct FaceCorner {
        size_t position;
        size_t texcoord;
        size_t normal;
    };
    std::vector<std::vector<FaceCorner>> faces;

    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    size_t lineStart = 0;
    while (lineStart <= text.size()) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string::npos)
            lineEnd = text.size();
        std::string_view line(text.data() + lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;

        // Tokenize (leading keyword + arguments).
        std::vector<std::string_view> tokens;
        size_t tokenStart = 0;
        while (tokenStart <= line.size()) {
            size_t tokenEnd = line.find(' ', tokenStart);
            if (tokenEnd == std::string::npos)
                tokenEnd = line.size();
            if (tokenEnd > tokenStart)
                tokens.push_back(line.substr(tokenStart, tokenEnd - tokenStart));
            tokenStart = tokenEnd + 1;
        }
        if (tokens.empty())
            continue;

        if (tokens[0] == "v" && tokens.size() >= 4) {
            positions.push_back({std::strtof(std::string(tokens[1]).c_str(), nullptr),
                                 std::strtof(std::string(tokens[2]).c_str(), nullptr),
                                 std::strtof(std::string(tokens[3]).c_str(), nullptr)});
        } else if (tokens[0] == "vn" && tokens.size() >= 4) {
            normals.push_back({std::strtof(std::string(tokens[1]).c_str(), nullptr),
                               std::strtof(std::string(tokens[2]).c_str(), nullptr),
                               std::strtof(std::string(tokens[3]).c_str(), nullptr)});
        } else if (tokens[0] == "vt" && tokens.size() >= 3) {
            texcoords.push_back({std::strtof(std::string(tokens[1]).c_str(), nullptr),
                                 std::strtof(std::string(tokens[2]).c_str(), nullptr)});
        } else if (tokens[0] == "f" && tokens.size() >= 4) {
            std::vector<FaceCorner> face;
            for (size_t t = 1; t < tokens.size(); ++t) {
                const std::array<int, 3> parsed = parseObjFaceToken(tokens[t]);
                FaceCorner corner{resolveObjIndex(parsed[0], positions.size()),
                                  resolveObjIndex(parsed[1], texcoords.size()),
                                  resolveObjIndex(parsed[2], normals.size())};
                if (corner.position == SIZE_MAX)
                    break;
                face.push_back(corner);
            }
            if (face.size() >= 3)
                faces.push_back(std::move(face));
        }
    }

    if (faces.empty()) {
        VLK_LOG_ERROR("MeshLoader: '{}' has no OBJ faces", path.string());
        return {};
    }

    MeshData out;
    out.vertices.reserve(positions.size());
    // No vertex dedup: every face corner expands into its own vertex (basic
    // support; hard edges stay intact this way too).
    for (const std::vector<FaceCorner>& face : faces) {
        for (size_t corner = 2; corner < face.size(); ++corner) {
            const FaceCorner fan[3] = {face[0], face[corner - 1], face[corner]};
            const uint32_t base = static_cast<uint32_t>(out.vertices.size());
            for (const FaceCorner& c : fan) {
                Vertex& vertex = out.vertices.emplace_back();
                vertex.position = positions[c.position];
                vertex.normal = c.normal < normals.size() ? normals[c.normal] : glm::vec3(0.0f);
                vertex.uv = c.texcoord < texcoords.size()
                                ? glm::vec2(texcoords[c.texcoord].x, 1.0f - texcoords[c.texcoord].y)
                                : glm::vec2(0.0f);
            }
            out.indices.push_back(base);
            out.indices.push_back(base + 1);
            out.indices.push_back(base + 2);
        }
    }
    return out;
}

// -- STL ---------------------------------------------------------------------------

bool readBinaryStl(std::vector<uint8_t>& bytes, MeshData& out) {
    if (bytes.size() < 84)
        return false;
    uint32_t triangleCount = 0;
    std::memcpy(&triangleCount, bytes.data() + 80, sizeof(triangleCount));
    const size_t expected = 84 + static_cast<size_t>(triangleCount) * 50;
    if (triangleCount == 0 || expected != bytes.size())
        return false;

    out.vertices.reserve(static_cast<size_t>(triangleCount) * 3);
    out.indices.reserve(static_cast<size_t>(triangleCount) * 3);
    const uint8_t* cursor = bytes.data() + 84;
    for (uint32_t t = 0; t < triangleCount; ++t) {
        cursor += 12; // facet normal (recomputed from the winding instead)
        const uint32_t vertexBase = static_cast<uint32_t>(out.vertices.size());
        for (int v = 0; v < 3; ++v) {
            float position[3];
            std::memcpy(position, cursor, sizeof(position));
            cursor += sizeof(position);
            Vertex& vertex = out.vertices.emplace_back();
            vertex.position = {position[0], position[1], position[2]};
            vertex.normal = glm::vec3(0.0f);
            vertex.uv = glm::vec2(0.0f);
        }
        cursor += 2; // attribute byte count
        out.indices.push_back(vertexBase);
        out.indices.push_back(vertexBase + 1);
        out.indices.push_back(vertexBase + 2);
    }
    return true;
}

MeshData loadStl(const std::filesystem::path& path) {
    std::vector<std::byte> bytes;
    if (!fs::readFileBytes(path.string(), bytes)) {
        VLK_LOG_ERROR("MeshLoader: cannot read STL '{}'", path.string());
        return {};
    }

    MeshData out;
    std::vector<uint8_t> raw(bytes.size());
    std::memcpy(raw.data(), bytes.data(), bytes.size());

    // Binary STL (the common case): 80-byte header, uint32 count, 50 bytes
    // per triangle. The size check disambiguates files whose header starts
    // with "solid".
    if (readBinaryStl(raw, out))
        return out;

    // ASCII STL: collect "vertex x y z" lines, every 3 form a triangle.
    std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    size_t lineStart = 0;
    glm::vec3 triangle[3];
    int vertexSlot = 0;
    while (lineStart < text.size()) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string::npos)
            lineEnd = text.size();
        std::string_view line(text.data() + lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;

        const size_t keywordEnd = line.find(' ');
        if (keywordEnd == std::string::npos)
            continue;
        const std::string_view keyword = line.substr(0, keywordEnd);
        if (keyword != "vertex")
            continue;

        float x, y, z;
        if (std::sscanf(std::string(line.substr(keywordEnd)).c_str(), "%f %f %f", &x, &y, &z) != 3)
            continue;
        triangle[vertexSlot] = {x, y, z};
        if (++vertexSlot < 3)
            continue;
        vertexSlot = 0;

        const uint32_t base = static_cast<uint32_t>(out.vertices.size());
        for (int v = 0; v < 3; ++v) {
            Vertex& vertex = out.vertices.emplace_back();
            vertex.position = triangle[v];
            vertex.normal = glm::vec3(0.0f);
            vertex.uv = glm::vec2(0.0f);
        }
        out.indices.push_back(base);
        out.indices.push_back(base + 1);
        out.indices.push_back(base + 2);
    }

    if (out.vertices.empty()) {
        VLK_LOG_ERROR("MeshLoader: '{}' is not a readable binary or ASCII STL", path.string());
        return {};
    }
    return out;
}

// -- PLY ---------------------------------------------------------------------------

enum class PlyScalar : uint8_t {
    Int8,
    Uint8,
    Int16,
    Uint16,
    Int32,
    Uint32,
    Float32,
    Float64,
};

struct PlyProperty {
    PlyScalar type = PlyScalar::Float32;
    bool isList = false; // face element: list of indices
    PlyScalar countType = PlyScalar::Uint8;
    PlyScalar listType = PlyScalar::Int32;
};

struct PlyElement {
    std::string name;
    size_t count = 0;
    std::vector<std::pair<std::string, PlyProperty>> properties;
    size_t fixedRowSize = 0; // binary: bytes per row when no list property
    size_t listPropertyIndex = SIZE_MAX;
};

float plyScalarAsFloat(const uint8_t* data, PlyScalar type, bool bigEndian) {
    auto readUnsigned = [bigEndian](const uint8_t* p, size_t size) {
        uint64_t value = 0;
        for (size_t i = 0; i < size; ++i)
            value = bigEndian ? (value << 8) | p[i] : value | (static_cast<uint64_t>(p[i]) << (8 * i));
        return value;
    };
    auto readSigned = [bigEndian](const uint8_t* p, size_t size) {
        uint64_t raw = 0;
        for (size_t i = 0; i < size; ++i)
            raw = bigEndian ? (raw << 8) | p[i] : raw | (static_cast<uint64_t>(p[i]) << (8 * i));
        const uint64_t signBit = 1ull << (size * 8 - 1);
        if (raw & signBit)
            return static_cast<int64_t>(raw) - static_cast<int64_t>(1ull << (size * 8));
        return static_cast<int64_t>(raw);
    };
    switch (type) {
        case PlyScalar::Int8: return static_cast<float>(static_cast<int8_t>(data[0]));
        case PlyScalar::Uint8: return static_cast<float>(data[0]);
        case PlyScalar::Int16: return static_cast<float>(readSigned(data, 2));
        case PlyScalar::Uint16: return static_cast<float>(readUnsigned(data, 2));
        case PlyScalar::Int32: return static_cast<float>(readSigned(data, 4));
        case PlyScalar::Uint32: return static_cast<float>(readUnsigned(data, 4));
        case PlyScalar::Float32: {
            uint32_t bits = static_cast<uint32_t>(readUnsigned(data, 4));
            float value = 0.0f;
            std::memcpy(&value, &bits, sizeof(value));
            return value;
        }
        case PlyScalar::Float64: {
            uint64_t bits = readUnsigned(data, 8);
            double value = 0.0;
            std::memcpy(&value, &bits, sizeof(value));
            return static_cast<float>(value);
        }
    }
    return 0.0f;
}

size_t plyScalarSize(PlyScalar type) {
    switch (type) {
        case PlyScalar::Int8:
        case PlyScalar::Uint8: return 1;
        case PlyScalar::Int16:
        case PlyScalar::Uint16: return 2;
        case PlyScalar::Int32:
        case PlyScalar::Uint32:
        case PlyScalar::Float32: return 4;
        case PlyScalar::Float64: return 8;
    }
    return 4;
}

bool plyScalarFromName(const std::string& name, PlyScalar& out) {
    static const std::pair<const char*, PlyScalar> table[] = {
        {"char", PlyScalar::Int8},     {"int8", PlyScalar::Int8},
        {"uchar", PlyScalar::Uint8},   {"uint8", PlyScalar::Uint8},
        {"short", PlyScalar::Int16},   {"int16", PlyScalar::Int16},
        {"ushort", PlyScalar::Uint16}, {"uint16", PlyScalar::Uint16},
        {"int", PlyScalar::Int32},     {"int32", PlyScalar::Int32},
        {"uint", PlyScalar::Uint32},   {"uint32", PlyScalar::Uint32},
        {"float", PlyScalar::Float32}, {"float32", PlyScalar::Float32},
        {"double", PlyScalar::Float64}, {"float64", PlyScalar::Float64},
    };
    for (const auto& [key, type] : table) {
        if (name == key) {
            out = type;
            return true;
        }
    }
    return false;
}

MeshData loadPly(const std::filesystem::path& path) {
    std::vector<std::byte> bytes;
    if (!fs::readFileBytes(path.string(), bytes)) {
        VLK_LOG_ERROR("MeshLoader: cannot read PLY '{}'", path.string());
        return {};
    }
    std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());

    // Header: everything up to and including "end_header".
    const size_t headerEnd = text.find("end_header");
    if (text.substr(0, 3) != "ply" || headerEnd == std::string::npos) {
        VLK_LOG_ERROR("MeshLoader: '{}' is not a PLY file", path.string());
        return {};
    }
    const size_t headerEndLine = text.find('\n', headerEnd);
    if (headerEndLine == std::string::npos) {
        VLK_LOG_ERROR("MeshLoader: malformed PLY header in '{}'", path.string());
        return {};
    }

    std::string format = "ascii";
    std::vector<PlyElement> elements;
    PlyElement* currentElement = nullptr;
    {
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        size_t lineStart = 0;
        while (lineStart < headerEndLine) {
            size_t lineEnd = text.find('\n', lineStart);
            if (lineEnd == std::string::npos || lineEnd > headerEndLine)
                lineEnd = headerEndLine;
            std::string_view line(text.data() + lineStart, lineEnd - lineStart);
            lineStart = lineEnd + 1;
            if (line.empty() || line[0] == '#')
                continue;
            const size_t space = line.find(' ');
            const std::string keyword(line.substr(0, space == std::string_view::npos
                                                         ? line.size()
                                                         : space));
            const std::string rest(
                line.substr(keyword.size() + (space == std::string_view::npos ? 0 : 1)));
            if (keyword == "format") {
                format = rest.substr(0, rest.find(' '));
            } else if (keyword == "element") {
                const size_t split = rest.find(' ');
                currentElement = &elements.emplace_back();
                currentElement->name = rest.substr(0, split);
                currentElement->count =
                    static_cast<size_t>(std::atoll(rest.substr(split + 1).c_str()));
            } else if (keyword == "property" && currentElement != nullptr) {
                std::vector<std::string> tokens;
                size_t start = 0;
                while (start < rest.size()) {
                    size_t end = rest.find(' ', start);
                    if (end == std::string::npos)
                        end = rest.size();
                    if (end > start)
                        tokens.push_back(rest.substr(start, end - start));
                    start = end + 1;
                }
                if (tokens.size() >= 2 && tokens[0] == "list") {
                    PlyProperty listProperty;
                    listProperty.isList = true;
                    plyScalarFromName(tokens[1], listProperty.countType);
                    plyScalarFromName(tokens[2], listProperty.listType);
                    const std::string propertyName =
                        tokens.size() >= 4 ? tokens[3] : "vertex_indices";
                    currentElement->listPropertyIndex = currentElement->properties.size();
                    currentElement->properties.emplace_back(propertyName, listProperty);
                } else if (tokens.size() >= 3) {
                    PlyProperty property;
                    plyScalarFromName(tokens[1], property.type);
                    currentElement->properties.emplace_back(tokens[2], property);
                    currentElement->fixedRowSize += plyScalarSize(property.type);
                }
            }
        }
    }

    // Locate the vertex + face elements.
    PlyElement* vertexElement = nullptr;
    PlyElement* faceElement = nullptr;
    for (PlyElement& element : elements) {
        if (element.name == "vertex")
            vertexElement = &element;
        else if (element.name == "face")
            faceElement = &element;
    }
    if (vertexElement == nullptr || vertexElement->count == 0) {
        VLK_LOG_ERROR("MeshLoader: '{}' has no PLY vertex element", path.string());
        return {};
    }

    // Property offsets for the vertex row.
    auto propertySlot = [](const PlyElement& element, const char* name) -> int {
        for (size_t i = 0; i < element.properties.size(); ++i) {
            if (element.properties[i].first == name)
                return static_cast<int>(i);
        }
        return -1;
    };
    const int xSlot = propertySlot(*vertexElement, "x");
    const int ySlot = propertySlot(*vertexElement, "y");
    const int zSlot = propertySlot(*vertexElement, "z");
    const int nxSlot = propertySlot(*vertexElement, "nx");
    const int nySlot = propertySlot(*vertexElement, "ny");
    const int nzSlot = propertySlot(*vertexElement, "nz");
    const int sSlot = propertySlot(*vertexElement, "s") >= 0 ? propertySlot(*vertexElement, "s")
                                                            : propertySlot(*vertexElement, "u");
    const int tSlot = propertySlot(*vertexElement, "t") >= 0 ? propertySlot(*vertexElement, "t")
                                                            : propertySlot(*vertexElement, "v");
    if (xSlot < 0 || ySlot < 0 || zSlot < 0) {
        VLK_LOG_ERROR("MeshLoader: '{}' PLY vertices lack x/y/z", path.string());
        return {};
    }

    MeshData out;
    out.vertices.resize(vertexElement->count);
    const bool isAscii = format == "ascii";
    const bool bigEndian = format == "binary_big_endian";
    size_t cursor = headerEndLine + 1; // byte offset into `text`/`bytes`

    auto vertexComponent = [&](const uint8_t* rowData, size_t rowSize, int slot, float& out_) {
        // ASCII rows: parse the (slot)th number; binary rows: read the
        // property's bytes directly.
        if (isAscii) {
            size_t index = 0;
            size_t position = 0;
            std::string_view lineView(reinterpret_cast<const char*>(rowData), rowSize);
            while (position < lineView.size()) {
                while (position < lineView.size() && lineView[position] == ' ')
                    ++position;
                const size_t end = lineView.find(' ', position);
                const size_t tokenEnd = end == std::string_view::npos ? lineView.size() : end;
                if (tokenEnd > position) {
                    if (index == static_cast<size_t>(slot)) {
                        out_ = std::strtof(std::string(lineView.substr(position,
                                                                       tokenEnd - position))
                                               .c_str(),
                                           nullptr);
                        return;
                    }
                    ++index;
                }
                position = tokenEnd + 1;
            }
            out_ = 0.0f;
        } else {
            size_t offset = 0;
            for (int i = 0; i < slot; ++i)
                offset += plyScalarSize(vertexElement->properties[static_cast<size_t>(i)]
                                            .second.type);
            out_ = plyScalarAsFloat(rowData + offset,
                                    vertexElement->properties[static_cast<size_t>(slot)]
                                        .second.type,
                                    bigEndian);
        }
    };

    const uint8_t* base = reinterpret_cast<const uint8_t*>(bytes.data());
    for (size_t v = 0; v < vertexElement->count; ++v) {
        const uint8_t* rowData = base + cursor;
        size_t rowSize = 0;
        if (isAscii) {
            size_t lineEnd = text.find('\n', cursor);
            if (lineEnd == std::string::npos)
                lineEnd = text.size();
            rowSize = lineEnd - cursor;
            cursor = lineEnd + 1;
        } else {
            cursor += vertexElement->fixedRowSize;
        }
        Vertex& vertex = out.vertices[v];
        vertex.normal = glm::vec3(0.0f);
        vertex.uv = glm::vec2(0.0f);
        vertexComponent(rowData, rowSize, xSlot, vertex.position.x);
        vertexComponent(rowData, rowSize, ySlot, vertex.position.y);
        vertexComponent(rowData, rowSize, zSlot, vertex.position.z);
        float nx = 0.0f, ny = 0.0f, nz = 0.0f, s = 0.0f, t = 0.0f;
        if (nxSlot >= 0 && nySlot >= 0 && nzSlot >= 0) {
            vertexComponent(rowData, rowSize, nxSlot, nx);
            vertexComponent(rowData, rowSize, nySlot, ny);
            vertexComponent(rowData, rowSize, nzSlot, nz);
            vertex.normal = {nx, ny, nz};
        }
        if (sSlot >= 0 && tSlot >= 0) {
            vertexComponent(rowData, rowSize, sSlot, s);
            vertexComponent(rowData, rowSize, tSlot, t);
            vertex.uv = {s, t};
        }
    }

    // Faces: list-of-int elements, tri/quad fan-triangulated. Binary rows of
    // any other element in between would desync the stream; real-world files
    // order vertex first and face second (or omit faces), which this reader
    // handles by decoding rows strictly in element order.
    if (faceElement != nullptr && faceElement->count > 0) {
        if (faceElement->listPropertyIndex == SIZE_MAX) {
            VLK_LOG_ERROR("MeshLoader: '{}' PLY face element has no list property "
                          "(fixed-index faces are not supported)",
                          path.string());
            return {};
        }
        for (size_t f = 0; f < faceElement->count; ++f) {
            std::vector<uint32_t> face;
            if (isAscii) {
                size_t lineEnd = text.find('\n', cursor);
                if (lineEnd == std::string::npos)
                    lineEnd = text.size();
                std::string_view line(text.data() + cursor, lineEnd - cursor);
                cursor = lineEnd + 1;
                size_t position = 0;
                while (position < line.size()) {
                    while (position < line.size() && line[position] == ' ')
                        ++position;
                    const size_t end = line.find(' ', position);
                    const size_t tokenEnd = end == std::string_view::npos ? line.size() : end;
                    if (tokenEnd > position)
                        face.push_back(static_cast<uint32_t>(
                            std::atoll(std::string(line.substr(position, tokenEnd - position))
                                           .c_str())));
                    position = tokenEnd + 1;
                }
                if (!face.empty())
                    face.erase(face.begin()); // leading list count token
            } else {
                const PlyProperty& listProperty =
                    faceElement->properties[faceElement->listPropertyIndex].second;
                const uint64_t listCount = static_cast<uint64_t>(
                    plyScalarAsFloat(base + cursor, listProperty.countType, bigEndian));
                cursor += plyScalarSize(listProperty.countType);
                for (uint64_t i = 0; i < listCount; ++i) {
                    face.push_back(static_cast<uint32_t>(plyScalarAsFloat(
                        base + cursor, listProperty.listType, bigEndian)));
                    cursor += plyScalarSize(listProperty.listType);
                }
            }

            for (size_t corner = 2; corner < face.size(); ++corner) {
                const uint32_t triangle[3] = {face[0], face[corner - 1], face[corner]};
                bool valid = true;
                for (uint32_t index : triangle)
                    valid &= index < out.vertices.size();
                if (!valid)
                    continue;
                out.indices.push_back(triangle[0]);
                out.indices.push_back(triangle[1]);
                out.indices.push_back(triangle[2]);
            }
        }
    }

    if (out.indices.empty()) {
        VLK_LOG_ERROR("MeshLoader: '{}' produced no PLY geometry", path.string());
        return {};
    }
    return out;
}

} // namespace

MeshData loadMesh(std::string_view assetPath) {
    const std::filesystem::path path = resolveAssetPath(assetPath);
    const std::string extension = fs::extension(fs::normalized(assetPath));

    MeshData mesh;
    if (extension == "gltf" || extension == "glb") {
        mesh = loadGltf(path);
    } else if (extension == "obj") {
        mesh = loadObj(path);
    } else if (extension == "stl") {
        mesh = loadStl(path);
    } else if (extension == "ply") {
        mesh = loadPly(path);
    } else {
        VLK_LOG_ERROR("MeshLoader: unknown mesh extension '{}' in '{}'", extension, assetPath);
        return {};
    }

    // Normals: fill in any zero (unset) normals from the triangle winding.
    // glTF files carry normals when authored; OBJ/STL/PLY loaders may leave
    // them zero when the source had none.
    bool needsNormals = false;
    for (const Vertex& vertex : mesh.vertices) {
        if (glm::dot(vertex.normal, vertex.normal) < 1e-12f) {
            needsNormals = true;
            break;
        }
    }
    if (needsNormals && !mesh.vertices.empty())
        computeNormals(mesh);

    return mesh;
}

} // namespace vlk
