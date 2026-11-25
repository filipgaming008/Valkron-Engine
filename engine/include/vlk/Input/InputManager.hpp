#pragma once

#include "vlk/Core/Defines.hpp"
#include "vlk/Core/Hash.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Event/EventBus.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vlk {

class Window;

/// Tracks input state for one window and maps named actions onto keys and
/// mouse buttons.
///
/// The manager listens to mouse events on the global EventBus and polls the
/// window's native keyboard/mouse state (see beginFrame()). Game code reads
/// state through the is*/was* queries; action transitions are also published
/// as ActionPressed/ActionReleased events.
class VLK_API InputManager {
public:
    /// Subscribes to bus events; `window` must already have been initialized
    /// (a created native window is required for native polling).
    bool init(Window& window);

    /// Unsubscribes everything and drops transient state. Action bindings are
    /// kept until clearActions()/loadActionMap() replaces them.
    void shutdown();

    /// Per-frame update: refresh action held/pressed/released states (and
    /// publish ActionPressed/ActionReleased on transitions), then hand the
    /// mouse/scroll deltas accumulated since the previous beginFrame() to the
    /// frame. Call after Window::pollEvents(), before node updates.
    void beginFrame();

    // -- Polling API ---------------------------------------------------------

    /// Native window state (glfwGetKey). False outside the valid key range.
    bool isDown(KeyCode code) const;
    /// Native window state (glfwGetMouseButton).
    bool isDown(MouseButton button) const;
    bool isActionDown(StringId id) const;
    /// The action became held this frame.
    bool wasActionPressed(StringId id) const;
    /// The action was released this frame.
    bool wasActionReleased(StringId id) const;

    /// Absolute cursor position in window space (from MouseMoved events).
    void mousePos(double& x, double& y) const;
    /// Cursor movement accumulated since the previous beginFrame().
    void mouseDelta(double& dx, double& dy) const;
    /// Scroll movement accumulated since the previous beginFrame().
    void scrollDelta(double& dx, double& dy) const;

    // -- Action bindings -----------------------------------------------------

    void bindAction(std::string_view name, KeyCode key);
    void bindAction(std::string_view name, MouseButton button);
    void clearActions();

    /// Loads bindings from a JSON manifest:
    ///     { "actions": { "jump": { "keys": ["Space"], "mouse": [] } } }
    /// Key names are matched case-insensitively via keyCodeFromName(); mouse
    /// names are "left"/"right"/"middle"/"button1".."button8". Unresolvable
    /// entries are logged and skipped. Replaces all existing bindings.
    bool loadActionMap(const std::filesystem::path& jsonPath);

    /// Editor/UI gating: when set, action transitions are suppressed this
    /// frame (no ActionPressed/Released published; wasAction* queries return
    /// false) and mouse/scroll deltas are zeroed, so the UI's consumed input
    /// never reaches game logic. Held-state queries still reflect the native
    /// window. The application sets this each frame (e.g. from the editor's
    /// wantsMouse()/wantsKeyboard()).
    void setUIWantsInput(bool wants) { uiWantsInput_ = wants; }

private:
    struct ActionState {
        std::string name;
        uint64_t id = 0; // fnv1a64(name)
        std::vector<KeyCode> keys;
        std::vector<MouseButton> buttons;
        bool held = false;
        bool pressedThisFrame = false;
        bool releasedThisFrame = false;
    };

    /// Looks up (or creates) the action state for `name`.
    ActionState& actionFor(std::string_view name);

    Window* window_ = nullptr;
    std::vector<EventBus::Connection> connections_;

    // Cursor/scroll state. The accumulators absorb bus events during
    // pollEvents(); beginFrame() swaps them into the per-frame values below.
    double mousePosX_ = 0.0;
    double mousePosY_ = 0.0;
    double mouseDeltaX_ = 0.0;      // per-frame value, valid until next beginFrame
    double mouseDeltaY_ = 0.0;
    double mouseDeltaAccumX_ = 0.0; // live accumulator
    double mouseDeltaAccumY_ = 0.0;
    double scrollDeltaX_ = 0.0;
    double scrollDeltaY_ = 0.0;
    double scrollDeltaAccumX_ = 0.0;
    double scrollDeltaAccumY_ = 0.0;

    std::unordered_map<uint64_t, ActionState> actions_;

    /// Editor/UI gating flag (see setUIWantsInput).
    bool uiWantsInput_ = false;
};

} // namespace vlk
