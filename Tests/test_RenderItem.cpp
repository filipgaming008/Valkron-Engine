#include "Renderer/RenderItem.hpp"
#include "Renderer/Material.hpp"
#include "Renderer/GpuMesh.hpp"
#include "Renderer/CameraUniforms.hpp"
#include "Renderer/LightUniforms.hpp"
#include <gtest/gtest.h>

using namespace Valkron;

TEST(RenderItemTest, DefaultValues) {
    RenderItem item;
    EXPECT_EQ(item.material, nullptr);
    EXPECT_EQ(item.mesh, nullptr);
    EXPECT_EQ(item.model, glm::mat4(1.0f));
}

TEST(RenderItemTest, Assignment) {
    Material mat;
    GpuMesh mesh;

    RenderItem item;
    item.material = &mat;
    item.mesh = &mesh;
    item.model = glm::mat4(2.0f);

    EXPECT_EQ(item.material, &mat);
    EXPECT_EQ(item.mesh, &mesh);
    EXPECT_EQ(item.model, glm::mat4(2.0f));
}

TEST(RenderItemTest, CameraDataSize) {
    static_assert(sizeof(CameraData) == 144, "CameraData must be 144 bytes");
    SUCCEED();
}

TEST(RenderItemTest, LightDataSize) {
    static_assert(sizeof(LightData) == 64, "LightData must be 64 bytes");
    SUCCEED();
}
