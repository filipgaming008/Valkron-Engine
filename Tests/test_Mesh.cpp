#include "Renderer/Mesh.hpp"
#include <gtest/gtest.h>

using namespace Valkron;

TEST(MeshTest, DefaultEmpty) {
    Mesh mesh;
    EXPECT_TRUE(mesh.empty());
    EXPECT_EQ(mesh.getVertices().size(), 0u);
    EXPECT_EQ(mesh.getIndices().size(), 0u);
}

TEST(MeshTest, SetVertices) {
    Mesh mesh;
    std::vector<Vertex> verts(3);
    verts[0].position[0] = 1.0f;
    mesh.setVertices(verts);
    EXPECT_FALSE(mesh.empty());
    EXPECT_EQ(mesh.getVertices().size(), 3u);
    EXPECT_FLOAT_EQ(mesh.getVertices()[0].position[0], 1.0f);
}

TEST(MeshTest, SetIndices) {
    Mesh mesh;
    std::vector<unsigned int> idx = {0, 1, 2, 0, 2, 3};
    mesh.setIndices(idx);
    EXPECT_EQ(mesh.getIndices().size(), 6u);
    EXPECT_EQ(mesh.getIndices()[3], 0u);
}

TEST(MeshTest, MutableAccessors) {
    Mesh mesh;
    auto& verts = mesh.getVerticesMutable();
    verts.emplace_back();
    verts[0].normal[1] = 1.0f;
    EXPECT_EQ(mesh.getVertices().size(), 1u);
    EXPECT_FLOAT_EQ(mesh.getVertices()[0].normal[1], 1.0f);
}
