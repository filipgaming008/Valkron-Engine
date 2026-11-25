#include <vlk/Event/EventBus.hpp>
#include <vlk/Event/EngineEvents.hpp>
#include <vlk/Node/Node.hpp>
#include <vlk/Serialize/JsonSerializer.hpp>
#include <vlk/UI/Widget.hpp>

#include <gtest/gtest.h>

using namespace vlk;

namespace {

void publishMouseMove(double x, double y) {
    EventBus::get().publish(MouseMoved{0, x, y, 0.0, 0.0});
}

void publishMouseClick() {
    EventBus::get().publish(MouseButtonPressed{0, 0, 0});
    EventBus::get().publish(MouseButtonReleased{0, 0, 0});
}

class WidgetTree : public ::testing::Test {
protected:
    void SetUp() override {
        root = std::make_shared<Node>("ui-root");
        root->startTree();
    }
    void TearDown() override {
        root->destroyTree();
    }
    std::shared_ptr<Node> root;
};

} // namespace

TEST_F(WidgetTree, AnchorLayoutMath) {
    auto panel = std::make_shared<Panel>("panel");
    root->addChild(panel);

    // Full-screen panel via anchors.
    panel->anchors = {0, 0, 1, 1};
    panel->offsets = {0, 0, 0, 0};
    panel->layout({0, 0, 1280, 720});
    EXPECT_EQ(panel->rect.x, 0.0f);
    EXPECT_EQ(panel->rect.y, 0.0f);
    EXPECT_EQ(panel->rect.width, 1280.0f);
    EXPECT_EQ(panel->rect.height, 720.0f);

    // Child: absolute top-left 100x40 within the panel.
    auto button = std::make_shared<Button>("btn");
    panel->addChild(button);
    button->anchors = {0, 0, 0, 0};
    button->offsets = {100, 50, 160, 90}; // right/bottom offsets = distance
    panel->layout(panel->rect);
    EXPECT_EQ(button->rect.x, 100.0f);
    EXPECT_EQ(button->rect.y, 50.0f);
    EXPECT_FLOAT_EQ(button->rect.width, 60.0f);  // 160-100
    EXPECT_FLOAT_EQ(button->rect.height, 40.0f); // 90-50

    // Child centered at the bottom of the panel.
    auto bar = std::make_shared<ProgressBar>("bar");
    panel->addChild(bar);
    bar->anchors = {0.5f, 1.0f, 0.5f, 1.0f};
    bar->offsets = {-200, -60, 200, -20};
    panel->layout(panel->rect);
    EXPECT_FLOAT_EQ(bar->rect.x, 1280.0f / 2 - 200);
    EXPECT_FLOAT_EQ(bar->rect.y, 720.0f - 60);
    EXPECT_FLOAT_EQ(bar->rect.width, 400.0f);
    EXPECT_FLOAT_EQ(bar->rect.height, 40.0f);
}

TEST_F(WidgetTree, HitTestRespectsVisibility) {
    auto widget = std::make_shared<Button>("w");
    root->addChild(widget);
    widget->anchors = {0, 0, 0, 0};
    widget->offsets = {10, 10, 110, 60}; // rect 10,10 100x50
    widget->layout({0, 0, 1280, 720});

    EXPECT_TRUE(widget->hitTest({50, 30}));
    EXPECT_FALSE(widget->hitTest({5, 5}));
    EXPECT_FALSE(widget->hitTest({200, 200}));

    widget->visible = false;
    EXPECT_FALSE(widget->hitTest({50, 30}));
}

TEST_F(WidgetTree, ButtonClickEmitsPressed) {
    auto button = std::make_shared<Button>("btn");
    root->addChild(button);
    button->anchors = {0, 0, 0, 0};
    button->offsets = {100, 100, 200, 160}; // 100x60
    button->layout({0, 0, 1280, 720});

    int presses = 0;
    button->signal("pressed").connect([&] { ++presses; });

    // Click inside: hover, press, release.
    publishMouseMove(150, 130);
    EXPECT_TRUE(button->hovered);
    publishMouseClick();
    EXPECT_EQ(presses, 1);

    // Click outside (cursor not over the button).
    publishMouseMove(900, 700);
    publishMouseClick();
    EXPECT_EQ(presses, 1);

    // Press inside, release outside: no press (conventional click behavior).
    publishMouseMove(150, 130);
    EventBus::get().publish(MouseButtonPressed{0, 0, 0});
    EXPECT_TRUE(button->pressed);
    publishMouseMove(900, 700);
    EventBus::get().publish(MouseButtonReleased{0, 0, 0});
    EXPECT_EQ(presses, 1);
}

TEST_F(WidgetTree, ButtonFocusAccept) {
    auto button = std::make_shared<Button>("btn");
    root->addChild(button);

    int presses = 0;
    button->signal("pressed").connect([&] { ++presses; });

    button->setFocused(true);
    button->accept();
    EXPECT_EQ(presses, 1);

    button->setFocused(false);
    button->accept(); // still allowed programmatically (nav layer gates it)
    EXPECT_EQ(presses, 2);
}

TEST_F(WidgetTree, CheckBoxTogglesAndEmits) {
    auto box = std::make_shared<CheckBox>("box");
    root->addChild(box);
    box->anchors = {0, 0, 0, 0};
    box->offsets = {0, 0, 40, 40};
    box->layout({0, 0, 1280, 720});

    int toggles = 0;
    box->signal("toggled").connect([&] { ++toggles; });

    publishMouseMove(20, 20);
    publishMouseClick();
    EXPECT_TRUE(box->checked);
    EXPECT_EQ(toggles, 1);

    publishMouseClick();
    EXPECT_FALSE(box->checked);
    EXPECT_EQ(toggles, 2);
}

TEST_F(WidgetTree, SliderDragAndClamp) {
    auto slider = std::make_shared<Slider>("slider");
    root->addChild(slider);
    slider->anchors = {0, 0, 0, 0};
    slider->offsets = {0, 0, 200, 20}; // 200 wide track
    slider->layout({0, 0, 1280, 720});

    std::vector<float> changes;
    slider->signal("value_changed").connect([&] { changes.push_back(slider->value); });

    slider->setValue(0.5f, false);
    publishMouseMove(100, 10);          // hover middle
    EventBus::get().publish(MouseButtonPressed{0, 0, 0}); // press DOWN: drag starts
    EXPECT_FLOAT_EQ(slider->value, 0.5f);

    publishMouseMove(0, 10);            // drag to far left
    EXPECT_FLOAT_EQ(slider->value, 0.0f);
    publishMouseMove(500, 10);          // drag past the right edge -> clamps
    EXPECT_FLOAT_EQ(slider->value, 1.0f);

    EventBus::get().publish(MouseButtonReleased{0, 0, 0}); // release: drag ends
    EXPECT_FALSE(slider->pressed);

    ASSERT_EQ(changes.size(), 3u); // 0.5, 0.0, 1.0
    EXPECT_FLOAT_EQ(changes[0], 0.5f);
}

TEST_F(WidgetTree, SerializationRoundTrip) {
    registerNodeType<Panel>();
    registerNodeType<Button>();

    auto panel = std::make_shared<Panel>("menu");
    panel->anchors = {0, 0, 1, 1};
    panel->color = {0.1f, 0.2f, 0.3f, 0.9f};
    auto button = std::make_shared<Button>("start");
    button->anchors = {0.5f, 0.5f, 0.5f, 0.5f};
    button->offsets = {-60, -20, 60, 20};
    button->normalColor = {1, 0, 0, 1};
    panel->addChild(button);
    root->addChild(panel);

    SerializeNode tree;
    tree.makeObject();
    Serializer s(tree, true);
    panel->vlkSerialize(s);

    auto loaded = std::static_pointer_cast<Panel>(
        NodeTypeRegistry::get().createNode("Panel"));
    SerializeNode parsed;
    ASSERT_TRUE(JsonSerializer::fromJson(JsonSerializer::toJson(tree), parsed));
    Serializer load(parsed, false);
    loaded->vlkSerialize(load);

    EXPECT_EQ(loaded->name(), "menu");
    EXPECT_EQ(loaded->anchors, glm::vec4(0, 0, 1, 1));
    EXPECT_EQ(loaded->color, glm::vec4(0.1f, 0.2f, 0.3f, 0.9f));

    ASSERT_EQ(loaded->children().size(), 1u);
    auto* loadedButton = dynamic_cast<Button*>(loaded->children()[0].get());
    ASSERT_NE(loadedButton, nullptr);
    EXPECT_EQ(loadedButton->name(), "start");
    // Theme colors (normalColor etc.) are code-side constants; per-instance
    // tinting serializes through "color".
    EXPECT_EQ(loadedButton->color, button->color);
    EXPECT_EQ(loadedButton->anchors, glm::vec4(0.5f, 0.5f, 0.5f, 0.5f));
}
