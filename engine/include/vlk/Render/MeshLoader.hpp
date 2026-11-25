#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Render/Mesh.hpp"

#include <string_view>

namespace vlk {

/// CPU-side mesh loading from asset files. Returns a MeshData with
/// positions + normals + texcoords interleaved (Vertex) and uint32 indices.
///
/// Extension dispatch:
///   .gltf/.glb — full glTF 2.0 via cgltf: every primitive of every mesh in
///     the document merged into one MeshData (node transforms are NOT
///     applied; positions 3f, normals 3f — computed from the triangles when
///     absent — texcoords from TEXCOORD_0, zeros when absent; any accessor
///     component/normalized type is handled by cgltf's typed readers).
///   .obj       — minimal reader: v/vn/vt + f faces (v, v/vt, v//vn,
///     v/vt/vn; 1-based and relative indices; tri/quad fan-triangulated);
///     no vertex dedup; normals computed when absent; uv.v flipped
///     (OBJ's origin is bottom-left, the engine's is top-left).
///   .stl       — binary + ASCII; one triangle per facet, normals computed
///     from the winding.
///   .ply       — ASCII + binary little/big endian; x/y/z (+optional nx/ny/
///     nz, s/t or u/v texcoords) vertex rows and list-of-int face elements
///     (tri/quad fan-triangulated); normals computed when absent.
MeshData loadMesh(std::string_view assetPath);

} // namespace vlk
