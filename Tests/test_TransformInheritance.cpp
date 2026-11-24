#include "Scene/Entity.hpp"
#include "Scene/TransformComponent.hpp"

#include "glm/glm.hpp"
#include "glm/gtc/matrix_transform.hpp"
#include "glm/gtc/type_ptr.hpp"

#include <gtest/gtest.h>
#include <memory>

using namespace Valkron;

TEST(TransformInheritanceTest, RootTransformEqualsLocal) {
    Entity entity("Root");
    auto& transform = entity.addComponent<TransformComponent>();

    transform.setPosition(glm::vec3(1.0f, 2.0f, 3.0f));
    transform.setScale(glm::vec3(2.0f));

    const glm::mat4& local = transform.getLocalMatrix();
    const glm::mat4& world = transform.getModelMatrix();

    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            EXPECT_FLOAT_EQ(local[i][j], world[i][j]);
        }
    }
}

TEST(TransformInheritanceTest, ChildInheritsParentTransform) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    auto& parentTransform = parent->addComponent<TransformComponent>();
    auto& childTransform = child->addComponent<TransformComponent>();

    parentTransform.setPosition(glm::vec3(10.0f, 0.0f, 0.0f));
    childTransform.setPosition(glm::vec3(0.0f, 5.0f, 0.0f));

    child->setParent(parent.get());

    const glm::mat4& world = childTransform.getModelMatrix();

    glm::vec4 worldPos = world * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    EXPECT_FLOAT_EQ(worldPos.x, 10.0f);
    EXPECT_FLOAT_EQ(worldPos.y, 5.0f);
    EXPECT_FLOAT_EQ(worldPos.z, 0.0f);
}

TEST(TransformInheritanceTest, DeepHierarchy) {
    auto root = std::make_unique<Entity>("Root");
    auto mid = std::make_unique<Entity>("Mid");
    auto leaf = std::make_unique<Entity>("Leaf");

    auto& rootTransform = root->addComponent<TransformComponent>();
    auto& midTransform = mid->addComponent<TransformComponent>();
    auto& leafTransform = leaf->addComponent<TransformComponent>();

    rootTransform.setPosition(glm::vec3(1.0f, 0.0f, 0.0f));
    midTransform.setPosition(glm::vec3(0.0f, 2.0f, 0.0f));
    leafTransform.setPosition(glm::vec3(0.0f, 0.0f, 3.0f));

    mid->setParent(root.get());
    leaf->setParent(mid.get());

    const glm::mat4& world = leafTransform.getModelMatrix();

    glm::vec4 worldPos = world * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    EXPECT_FLOAT_EQ(worldPos.x, 1.0f);
    EXPECT_FLOAT_EQ(worldPos.y, 2.0f);
    EXPECT_FLOAT_EQ(worldPos.z, 3.0f);
}

TEST(TransformInheritanceTest, DirtyPropagation) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    auto& parentTransform = parent->addComponent<TransformComponent>();
    auto& childTransform = child->addComponent<TransformComponent>();

    parentTransform.setPosition(glm::vec3(10.0f, 0.0f, 0.0f));
    childTransform.setPosition(glm::vec3(0.0f, 5.0f, 0.0f));

    child->setParent(parent.get());

    glm::vec4 worldPosBefore = childTransform.getModelMatrix() * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    EXPECT_FLOAT_EQ(worldPosBefore.x, 10.0f);

    parentTransform.setPosition(glm::vec3(20.0f, 0.0f, 0.0f));

    glm::vec4 worldPosAfter = childTransform.getModelMatrix() * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    EXPECT_FLOAT_EQ(worldPosAfter.x, 20.0f);
}

TEST(TransformInheritanceTest, ScaleInheritance) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    auto& parentTransform = parent->addComponent<TransformComponent>();
    auto& childTransform = child->addComponent<TransformComponent>();

    parentTransform.setScale(glm::vec3(2.0f));
    childTransform.setPosition(glm::vec3(1.0f, 0.0f, 0.0f));

    child->setParent(parent.get());

    const glm::mat4& world = childTransform.getModelMatrix();
    glm::vec4 worldPos = world * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    EXPECT_FLOAT_EQ(worldPos.x, 2.0f);
}

TEST(TransformInheritanceTest, NoParentTransformComponent) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    auto& childTransform = child->addComponent<TransformComponent>();
    childTransform.setPosition(glm::vec3(1.0f, 2.0f, 3.0f));

    child->setParent(parent.get());

    const glm::mat4& world = childTransform.getModelMatrix();
    glm::vec4 worldPos = world * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    EXPECT_FLOAT_EQ(worldPos.x, 1.0f);
    EXPECT_FLOAT_EQ(worldPos.y, 2.0f);
    EXPECT_FLOAT_EQ(worldPos.z, 3.0f);
}
