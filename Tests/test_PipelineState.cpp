#include "Renderer/PipelineState.hpp"
#include <gtest/gtest.h>

using namespace Valkron;

TEST(PipelineStateTest, DefaultValues) {
    PipelineState ps;
    EXPECT_TRUE(ps.depthTest);
    EXPECT_TRUE(ps.depthWrite);
    EXPECT_EQ(ps.depthFunc, DepthFunc::Less);
    EXPECT_EQ(ps.blendMode, BlendMode::None);
    EXPECT_EQ(ps.cullMode, CullMode::Back);
}

TEST(PipelineStateTest, Equality) {
    PipelineState a;
    PipelineState b;
    EXPECT_EQ(a, b);

    b.depthTest = false;
    EXPECT_NE(a, b);

    b.depthTest = true;
    b.blendMode = BlendMode::Alpha;
    EXPECT_NE(a, b);
}

TEST(PipelineStateTest, HashConsistency) {
    PipelineState a;
    PipelineState b;
    EXPECT_EQ(a.hash(), b.hash());

    a.depthTest = false;
    b.depthTest = false;
    EXPECT_EQ(a.hash(), b.hash());
}

TEST(PipelineStateTest, HashDifferentiates) {
    PipelineState a;
    PipelineState b;
    b.depthTest = false;
    EXPECT_NE(a.hash(), b.hash());

    PipelineState c;
    c.blendMode = BlendMode::Additive;
    EXPECT_NE(a.hash(), c.hash());

    PipelineState d;
    d.cullMode = CullMode::Front;
    EXPECT_NE(a.hash(), d.hash());
}

TEST(PipelineStateTest, HashUsesAllFields) {
    PipelineState a;
    a.depthFunc = DepthFunc::Greater;
    PipelineState b;
    b.depthFunc = DepthFunc::Never;
    EXPECT_NE(a.hash(), b.hash());

    PipelineState c;
    c.depthWrite = false;
    PipelineState d;
    d.depthWrite = true;
    EXPECT_NE(c.hash(), d.hash());
}
