#include "Renderer/Material.hpp"
#include "Renderer/PipelineState.hpp"
#include <gtest/gtest.h>

using namespace Valkron;

TEST(MaterialTest, DefaultConstruction) {
    Material mat;
    EXPECT_FALSE(mat.getShader().valid());
    EXPECT_EQ(mat.getTextureCount(), 0u);
}

TEST(MaterialTest, PipelineStateDefault) {
    Material mat;
    const auto& ps = mat.getPipelineState();
    EXPECT_TRUE(ps.depthTest);
    EXPECT_TRUE(ps.depthWrite);
    EXPECT_EQ(ps.depthFunc, DepthFunc::Less);
    EXPECT_EQ(ps.blendMode, BlendMode::None);
    EXPECT_EQ(ps.cullMode, CullMode::Back);
}

TEST(MaterialTest, SetPipelineState) {
    Material mat;
    PipelineState ps;
    ps.depthTest = false;
    ps.blendMode = BlendMode::Additive;
    ps.cullMode = CullMode::Front;

    mat.setPipelineState(ps);
    const auto& got = mat.getPipelineState();
    EXPECT_FALSE(got.depthTest);
    EXPECT_EQ(got.blendMode, BlendMode::Additive);
    EXPECT_EQ(got.cullMode, CullMode::Front);
}

TEST(MaterialTest, SortKeyNoShaderConsistent) {
    Material a;
    Material b;
    EXPECT_EQ(a.getSortKey(), b.getSortKey());
}

TEST(MaterialTest, SortKeyReflectsPipelineState) {
    Material a;
    Material b;
    b.setPipelineState(PipelineState{});
    auto& psB = const_cast<PipelineState&>(b.getPipelineState());
    psB.depthTest = false;
    b.setPipelineState(psB);

    EXPECT_NE(a.getSortKey(), b.getSortKey());
}

TEST(MaterialTest, SortKeyOrdering) {
    Material a;
    Material b;

    PipelineState psA;
    psA.blendMode = BlendMode::None;
    a.setPipelineState(psA);

    PipelineState psB;
    psB.blendMode = BlendMode::Alpha;
    b.setPipelineState(psB);

    EXPECT_NE(a.getSortKey(), b.getSortKey());
}

TEST(MaterialTest, TextureSlots) {
    Material mat;
    EXPECT_EQ(mat.getTextureCount(), 0u);

    AssetHandle<Texture> empty;
    mat.setTexture(0, empty);
    EXPECT_EQ(mat.getTextureCount(), 1u);

    mat.setTexture(2, empty);
    EXPECT_EQ(mat.getTextureCount(), 3u);

    EXPECT_FALSE(mat.getTexture(0).valid());
    EXPECT_FALSE(mat.getTexture(1).valid());
    EXPECT_FALSE(mat.getTexture(2).valid());
    EXPECT_FALSE(mat.getTexture(99).valid());
}

TEST(MaterialTest, UniformsDoNotCrash) {
    Material mat;
    mat.setFloat("u_float", 1.5f);
    mat.setInt("u_int", 42);
    mat.setVec2("u_vec2", glm::vec2(1.0f, 2.0f));
    mat.setVec3("u_vec3", glm::vec3(1.0f, 2.0f, 3.0f));
    mat.setVec4("u_vec4", glm::vec4(1.0f, 2.0f, 3.0f, 4.0f));
    mat.setMat4("u_mat4", glm::mat4(1.0f));
    SUCCEED();
}
