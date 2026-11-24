#include "Scene/Entity.hpp"
#include <gtest/gtest.h>

#include <memory>

using namespace Valkron;

TEST(EntityParentingTest, SetParentBasic) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    child->setParent(parent.get());

    EXPECT_EQ(child->getParent(), parent.get());
    EXPECT_TRUE(parent->hasChildren());
    EXPECT_EQ(parent->getChildren().size(), 1u);
    EXPECT_EQ(parent->getChildren()[0], child.get());
}

TEST(EntityParentingTest, ChildrenManagement) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child1 = std::make_unique<Entity>("Child1");
    auto child2 = std::make_unique<Entity>("Child2");

    child1->setParent(parent.get());
    child2->setParent(parent.get());

    EXPECT_TRUE(parent->hasChildren());
    EXPECT_EQ(parent->getChildren().size(), 2u);
    EXPECT_EQ(parent->getChildren()[0], child1.get());
    EXPECT_EQ(parent->getChildren()[1], child2.get());
}

TEST(EntityParentingTest, Reparenting) {
    auto parentA = std::make_unique<Entity>("ParentA");
    auto parentB = std::make_unique<Entity>("ParentB");
    auto child = std::make_unique<Entity>("Child");

    child->setParent(parentA.get());
    EXPECT_EQ(parentA->getChildren().size(), 1u);

    child->setParent(parentB.get());
    EXPECT_EQ(parentA->getChildren().size(), 0u);
    EXPECT_EQ(parentB->getChildren().size(), 1u);
    EXPECT_EQ(child->getParent(), parentB.get());
}

TEST(EntityParentingTest, SetParentToNull) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    child->setParent(parent.get());
    EXPECT_EQ(child->getParent(), parent.get());

    child->setParent(nullptr);
    EXPECT_EQ(child->getParent(), nullptr);
    EXPECT_EQ(parent->getChildren().size(), 0u);
}

TEST(EntityParentingTest, IsChildOf) {
    auto grandparent = std::make_unique<Entity>("Grandparent");
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    parent->setParent(grandparent.get());
    child->setParent(parent.get());

    EXPECT_TRUE(child->isChildOf(parent.get()));
    EXPECT_TRUE(child->isChildOf(grandparent.get()));
    EXPECT_FALSE(parent->isChildOf(child.get()));
    EXPECT_FALSE(grandparent->isChildOf(child.get()));
}

TEST(EntityParentingTest, CyclePrevention) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    child->setParent(parent.get());

    parent->setParent(child.get());
    EXPECT_EQ(parent->getParent(), nullptr);
    EXPECT_EQ(child->getParent(), parent.get());
}

TEST(EntityParentingTest, SelfParentingPrevention) {
    auto entity = std::make_unique<Entity>("Self");

    entity->setParent(entity.get());
    EXPECT_EQ(entity->getParent(), nullptr);
    EXPECT_FALSE(entity->hasChildren());
}

TEST(EntityParentingTest, IsHierarchyActive) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    child->setParent(parent.get());

    EXPECT_TRUE(child->isHierarchyActive());

    parent->setActive(false);
    EXPECT_FALSE(child->isHierarchyActive());

    parent->setActive(true);
    EXPECT_TRUE(child->isHierarchyActive());

    child->setActive(false);
    EXPECT_FALSE(child->isActive());
    EXPECT_TRUE(child->isHierarchyActive());
}

TEST(EntityParentingTest, DeepHierarchyActive) {
    auto root = std::make_unique<Entity>("Root");
    auto mid = std::make_unique<Entity>("Mid");
    auto leaf = std::make_unique<Entity>("Leaf");

    mid->setParent(root.get());
    leaf->setParent(mid.get());

    EXPECT_TRUE(leaf->isHierarchyActive());

    root->setActive(false);
    EXPECT_FALSE(leaf->isHierarchyActive());

    root->setActive(true);
    mid->setActive(false);
    EXPECT_FALSE(leaf->isHierarchyActive());

    mid->setActive(true);
    EXPECT_TRUE(leaf->isHierarchyActive());
}

TEST(EntityParentingTest, DestructorUnlinksParent) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    child->setParent(parent.get());
    EXPECT_EQ(parent->getChildren().size(), 1u);

    child.reset();
    EXPECT_EQ(parent->getChildren().size(), 0u);
}

TEST(EntityParentingTest, DestructorUnlinksChildren) {
    auto parent = std::make_unique<Entity>("Parent");
    auto child = std::make_unique<Entity>("Child");

    child->setParent(parent.get());

    parent.reset();
    EXPECT_EQ(child->getParent(), nullptr);
}
