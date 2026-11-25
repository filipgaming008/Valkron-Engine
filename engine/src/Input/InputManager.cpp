#include "vlk/Input/InputManager.hpp"

#include "vlk/Core/FileSystem.hpp"
#include "vlk/Core/Log.hpp"
#include "vlk/Input/KeyNames.hpp"
#include "vlk/Serialize/JsonSerializer.hpp"
#include "vlk/Serialize/Serialize.hpp"
#include "vlk/Window/Window.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <utility>

namespace vlk {

namespace {

/// Case-insensitive ASCII comparison (key/button names are ASCII).
bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

/// GLFW mouse button name (case-insensitive) -> GLFW button code.
bool mouseButtonFromName(std::string_view name, MouseButton& out) {
    struct ButtonNameEntry {
        std::string_view name;
        MouseButton button;
    };
    static constexpr ButtonNameEntry kButtonNames[] = {
        {"left",    GLFW_MOUSE_BUTTON_LEFT},
        {"right",   GLFW_MOUSE_BUTTON_RIGHT},
        {"middle",  GLFW_MOUSE_BUTTON_MIDDLE},
        {"button1", GLFW_MOUSE_BUTTON_1},
        {"button2", GLFW_MOUSE_BUTTON_2},
        {"button3", GLFW_MOUSE_BUTTON_3},
        {"button4", GLFW_MOUSE_BUTTON_4},
        {"button5", GLFW_MOUSE_BUTTON_5},
        {"button6", GLFW_MOUSE_BUTTON_6},
        {"button7", GLFW_MOUSE_BUTTON_7},
        {"button8", GLFW_MOUSE_BUTTON_8},
    };
    for (const ButtonNameEntry& entry : kButtonNames) {
        if (equalsIgnoreCase(entry.name, name)) {
            out = entry.button;
            return true;
        }
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool InputManager::init(Window& window) {
    if (window_) {
        VLK_LOG_WARN("Input: init called on an already-initialized InputManager");
        return false;
    }
    if (!window.native()) {
        VLK_LOG_ERROR("Input: cannot attach to a window that has not been created");
        return false;
    }
    window_ = &window;
    const uint32_t windowId = window.id();

    // Events from other windows are ignored; this manager tracks one window.
    EventBus& bus = EventBus::get();
    connections_.push_back(bus.subscribe<MouseMoved>(
        [this, windowId](const MouseMoved& event) {
            if (event.windowId != windowId)
                return false;
            mousePosX_ = event.x;
            mousePosY_ = event.y;
            mouseDeltaAccumX_ += event.dx;
            mouseDeltaAccumY_ += event.dy;
            return false;
        }));
    connections_.push_back(bus.subscribe<MouseScrolled>(
        [this, windowId](const MouseScrolled& event) {
            if (event.windowId != windowId)
                return false;
            scrollDeltaAccumX_ += event.dx;
            scrollDeltaAccumY_ += event.dy;
            return false;
        }));
    return true;
}

void InputManager::shutdown() {
    // Connection destructors unsubscribe from the bus.
    connections_.clear();
    window_ = nullptr;
    uiWantsInput_ = false;
    mousePosX_ = 0.0;
    mousePosY_ = 0.0;
    mouseDeltaX_ = 0.0;
    mouseDeltaY_ = 0.0;
    mouseDeltaAccumX_ = 0.0;
    mouseDeltaAccumY_ = 0.0;
    scrollDeltaX_ = 0.0;
    scrollDeltaY_ = 0.0;
    scrollDeltaAccumX_ = 0.0;
    scrollDeltaAccumY_ = 0.0;
}

// ---------------------------------------------------------------------------
// Per-frame update
// ---------------------------------------------------------------------------

void InputManager::beginFrame() {
    // Poll the window's native state for every bound code. Transitions are
    // collected and published after the loop so handlers can safely rebind
    // actions without invalidating the iteration above.
    std::vector<ActionPressed> pressed;
    std::vector<ActionReleased> released;

    for (auto& entry : actions_) {
        ActionState& action = entry.second;

        bool held = false;
        for (const KeyCode code : action.keys) {
            if (isDown(code)) {
                held = true;
                break;
            }
        }
        if (!held) {
            for (const MouseButton button : action.buttons) {
                if (isDown(button)) {
                    held = true;
                    break;
                }
            }
        }

        action.pressedThisFrame = held && !action.held;
        action.releasedThisFrame = !held && action.held;
        action.held = held;

        // UI gating: the editor consumed the input — suppress transitions so
        // no action events are queued and wasAction* queries report none.
        if (uiWantsInput_) {
            action.pressedThisFrame = false;
            action.releasedThisFrame = false;
        }

        if (action.pressedThisFrame)
            pressed.push_back(ActionPressed{action.id, action.name});
        else if (action.releasedThisFrame)
            released.push_back(ActionReleased{action.id, action.name});
    }

    EventBus& bus = EventBus::get();
    for (const ActionPressed& event : pressed)
        bus.publish(event);
    for (const ActionReleased& event : released)
        bus.publish(event);

    // Hand the deltas accumulated during this frame's event processing to the
    // frame and start a new accumulation window. When the UI consumed the
    // input, the game receives zeros (the accumulators still drain, so the
    // motion is not replayed on the next ungated frame).
    const double pendingMouseX = std::exchange(mouseDeltaAccumX_, 0.0);
    const double pendingMouseY = std::exchange(mouseDeltaAccumY_, 0.0);
    const double pendingScrollX = std::exchange(scrollDeltaAccumX_, 0.0);
    const double pendingScrollY = std::exchange(scrollDeltaAccumY_, 0.0);
    mouseDeltaX_ = uiWantsInput_ ? 0.0 : pendingMouseX;
    mouseDeltaY_ = uiWantsInput_ ? 0.0 : pendingMouseY;
    scrollDeltaX_ = uiWantsInput_ ? 0.0 : pendingScrollX;
    scrollDeltaY_ = uiWantsInput_ ? 0.0 : pendingScrollY;
}

// ---------------------------------------------------------------------------
// Polling API
// ---------------------------------------------------------------------------

bool InputManager::isDown(KeyCode code) const {
    if (!window_ || !window_->native())
        return false;
    // Valid GLFW keys span GLFW_KEY_SPACE .. GLFW_KEY_LAST; other values would
    // trip GLFW's debug assert.
    if (code < GLFW_KEY_SPACE || code > GLFW_KEY_LAST)
        return false;
    return glfwGetKey(window_->native(), static_cast<int>(code)) == GLFW_PRESS;
}

bool InputManager::isDown(MouseButton button) const {
    if (!window_ || !window_->native())
        return false;
    if (button > GLFW_MOUSE_BUTTON_LAST)
        return false;
    return glfwGetMouseButton(window_->native(), static_cast<int>(button)) == GLFW_PRESS;
}

bool InputManager::isActionDown(StringId id) const {
    const auto it = actions_.find(id.hash());
    return it != actions_.end() && it->second.held;
}

bool InputManager::wasActionPressed(StringId id) const {
    const auto it = actions_.find(id.hash());
    return it != actions_.end() && it->second.pressedThisFrame;
}

bool InputManager::wasActionReleased(StringId id) const {
    const auto it = actions_.find(id.hash());
    return it != actions_.end() && it->second.releasedThisFrame;
}

void InputManager::mousePos(double& x, double& y) const {
    x = mousePosX_;
    y = mousePosY_;
}

void InputManager::mouseDelta(double& dx, double& dy) const {
    dx = mouseDeltaX_;
    dy = mouseDeltaY_;
}

void InputManager::scrollDelta(double& dx, double& dy) const {
    dx = scrollDeltaX_;
    dy = scrollDeltaY_;
}

// ---------------------------------------------------------------------------
// Action bindings
// ---------------------------------------------------------------------------

void InputManager::bindAction(std::string_view name, KeyCode key) {
    if (name.empty()) {
        VLK_LOG_WARN("Input: ignoring bindAction with an empty action name");
        return;
    }
    ActionState& action = actionFor(name);
    if (std::find(action.keys.begin(), action.keys.end(), key) == action.keys.end())
        action.keys.push_back(key);
}

void InputManager::bindAction(std::string_view name, MouseButton button) {
    if (name.empty()) {
        VLK_LOG_WARN("Input: ignoring bindAction with an empty action name");
        return;
    }
    ActionState& action = actionFor(name);
    if (std::find(action.buttons.begin(), action.buttons.end(), button) == action.buttons.end())
        action.buttons.push_back(button);
}

void InputManager::clearActions() {
    actions_.clear();
}

InputManager::ActionState& InputManager::actionFor(std::string_view name) {
    const uint64_t id = fnv1a64(name);
    auto [it, inserted] = actions_.try_emplace(id);
    if (inserted) {
        it->second.name = std::string(name);
        it->second.id = id;
    }
    return it->second;
}

// ---------------------------------------------------------------------------
// JSON manifest loader
// ---------------------------------------------------------------------------

bool InputManager::loadActionMap(const std::filesystem::path& jsonPath) {
    const std::string path = jsonPath.string();

    std::string text;
    if (!fs::readFileText(path, text)) {
        VLK_LOG_ERROR("Input: failed to read action map '{}'", path);
        return false;
    }

    SerializeNode root;
    if (!JsonSerializer::fromJson(text, root)) {
        VLK_LOG_ERROR("Input: failed to parse action map '{}' as JSON", path);
        return false;
    }

    const SerializeNode* actions = root.find("actions");
    if (!actions || !actions->isObject()) {
        VLK_LOG_ERROR("Input: action map '{}' is missing an \"actions\" object", path);
        return false;
    }

    clearActions();
    for (const auto& [actionName, entry] : actions->asObject()) {
        if (!entry.isObject()) {
            VLK_LOG_WARN("Input: action '{}' in '{}' is not an object; skipping", actionName, path);
            continue;
        }

        if (const SerializeNode* keys = entry.find("keys")) {
            if (!keys->isArray()) {
                VLK_LOG_WARN("Input: 'keys' of action '{}' in '{}' is not an array; skipping",
                             actionName, path);
            } else {
                for (const SerializeNode& keyNode : keys->asArray()) {
                    if (!keyNode.isString()) {
                        VLK_LOG_WARN("Input: non-string key entry for action '{}' in '{}'; skipping",
                                     actionName, path);
                        continue;
                    }
                    KeyCode code = 0;
                    if (!keyCodeFromName(keyNode.asString(), code)) {
                        VLK_LOG_WARN("Input: unknown key name '{}' for action '{}' in '{}'; skipping",
                                     keyNode.asString(), actionName, path);
                        continue;
                    }
                    bindAction(actionName, code);
                }
            }
        }

        if (const SerializeNode* mouse = entry.find("mouse")) {
            if (!mouse->isArray()) {
                VLK_LOG_WARN("Input: 'mouse' of action '{}' in '{}' is not an array; skipping",
                             actionName, path);
            } else {
                for (const SerializeNode& buttonNode : mouse->asArray()) {
                    if (!buttonNode.isString()) {
                        VLK_LOG_WARN("Input: non-string mouse entry for action '{}' in '{}'; skipping",
                                     actionName, path);
                        continue;
                    }
                    MouseButton button = 0;
                    if (!mouseButtonFromName(buttonNode.asString(), button)) {
                        VLK_LOG_WARN("Input: unknown mouse button name '{}' for action '{}' in '{}'; skipping",
                                     buttonNode.asString(), actionName, path);
                        continue;
                    }
                    bindAction(actionName, button);
                }
            }
        }
    }

    VLK_LOG_INFO("Input: loaded {} action(s) from '{}'", actions_.size(), path);
    return true;
}

} // namespace vlk
