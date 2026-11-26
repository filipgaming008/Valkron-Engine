#include "vlk/Window/Window.hpp"

#include "vlk/Core/Log.hpp"
#include "vlk/Event/EngineEvents.hpp"
#include "vlk/Event/EventBus.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <atomic>
#include <cstdlib>

namespace vlk {

namespace {

/// GLFW error -> engine log.
void glfwErrorCallback(int code, const char* description) {
    VLK_LOG_ERROR("Window: GLFW error {}: {}", code, description ? description : "unknown");
}

/// One-based ids handed out per created GLFW window.
uint32_t nextWindowId() {
    static std::atomic<uint32_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

/// GLFW platform init state (windowing runs on one thread).
bool& platformInitialized() {
    static bool initialized = false;
    return initialized;
}

/// The Window owning a GLFW window, or null when detached/destroyed.
Window* windowFromGLFW(GLFWwindow* window) {
    return window ? static_cast<Window*>(glfwGetWindowUserPointer(window)) : nullptr;
}

} // namespace

// ---------------------------------------------------------------------------
// Platform lifecycle
// ---------------------------------------------------------------------------

bool Window::initPlatformGLFW() {
    if (platformInitialized())
        return true;
    glfwSetErrorCallback(glfwErrorCallback);

    // Prefer X11 (XWayland on Wayland desktops): the vendored ImGui GLFW
    // backend disables OS viewports under native Wayland, which would keep
    // the editor's Game window from popping out (ED-8). Two-pass init: if
    // X11 is unavailable (no XWayland), retry with the default platform
    // selection. VALKRON_WAYLAND=1 opts out and pins native Wayland.
    const bool preferWayland = std::getenv("VALKRON_WAYLAND") != nullptr;
    if (!preferWayland) {
        glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
        if (glfwInit()) {
            platformInitialized() = true;
            VLK_LOG_INFO("Window: GLFW {} initialized (X11/XWayland preferred "
                         "for editor viewport pop-out)", glfwGetVersionString());
            return true;
        }
        // X11 unavailable — reset to GLFW's default platform choice.
        glfwInitHint(GLFW_PLATFORM, GLFW_ANY_PLATFORM);
    }
    if (!glfwInit()) {
        VLK_LOG_ERROR("Window: glfwInit failed");
        return false;
    }
    platformInitialized() = true;
    VLK_LOG_INFO("Window: GLFW {} initialized", glfwGetVersionString());
    return true;
}

void Window::shutdownPlatformGLFW() {
    if (!platformInitialized())
        return;
    glfwTerminate();
    glfwSetErrorCallback(nullptr);
    platformInitialized() = false;
    VLK_LOG_INFO("Window: GLFW terminated");
}

void Window::pollEvents() {
    if (!platformInitialized()) {
        VLK_LOG_WARN("Window: pollEvents called before initPlatformGLFW");
        return;
    }
    glfwPollEvents();
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool Window::init(const WindowConfig& config) {
    if (window_) {
        VLK_LOG_WARN("Window: init called on an already-initialized window");
        return false;
    }
    // Defensive: the platform is normally initialized by the application.
    if (!platformInitialized() && !initPlatformGLFW())
        return false;

    glfwDefaultWindowHints();
    glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
    glfwWindowHint(GLFW_RESIZABLE, config.resizable ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_MAXIMIZED, config.maximized ? GLFW_TRUE : GLFW_FALSE);
    // The Vulkan renderer creates the surface; no GL/GLES context is wanted.
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);

    GLFWwindow* window = glfwCreateWindow(static_cast<int>(config.width),
                                          static_cast<int>(config.height),
                                          config.title.c_str(), nullptr, nullptr);
    if (!window) {
        VLK_LOG_ERROR("Window: failed to create window '{}' ({}x{})",
                      config.title, config.width, config.height);
        return false;
    }

    window_ = window;
    id_ = nextWindowId();
    config_ = config;
    lastCursorX_ = 0.0;
    lastCursorY_ = 0.0;
    hasCursorPos_ = false;

    // A maximized window can differ from the requested size; keep the config
    // in sync with reality.
    int windowWidth = 0;
    int windowHeight = 0;
    glfwGetWindowSize(window_, &windowWidth, &windowHeight);
    if (windowWidth > 0)
        config_.width = static_cast<uint32_t>(windowWidth);
    if (windowHeight > 0)
        config_.height = static_cast<uint32_t>(windowHeight);

    glfwSetWindowUserPointer(window_, this);
    glfwSetFramebufferSizeCallback(window_, framebufferResizeCallback);
    glfwSetWindowCloseCallback(window_, windowCloseCallback);
    glfwSetWindowIconifyCallback(window_, windowIconifyCallback);
    glfwSetWindowFocusCallback(window_, windowFocusCallback);
    glfwSetKeyCallback(window_, keyCallback);
    glfwSetCharCallback(window_, charCallback);
    glfwSetMouseButtonCallback(window_, mouseButtonCallback);
    glfwSetCursorPosCallback(window_, cursorPosCallback);
    glfwSetScrollCallback(window_, scrollCallback);
    glfwSetCursorEnterCallback(window_, cursorEnterCallback);

    VLK_LOG_INFO("Window: created '{}' (id {}, {}x{})",
                 config_.title, id_, config_.width, config_.height);
    return true;
}

Window::~Window() {
    destroy();
}

void Window::destroy() {
    if (!window_)
        return;
    // Detach callbacks first so nothing fires against a dying window.
    glfwSetWindowUserPointer(window_, nullptr);
    glfwSetFramebufferSizeCallback(window_, nullptr);
    glfwSetWindowCloseCallback(window_, nullptr);
    glfwSetWindowIconifyCallback(window_, nullptr);
    glfwSetWindowFocusCallback(window_, nullptr);
    glfwSetKeyCallback(window_, nullptr);
    glfwSetCharCallback(window_, nullptr);
    glfwSetMouseButtonCallback(window_, nullptr);
    glfwSetCursorPosCallback(window_, nullptr);
    glfwSetScrollCallback(window_, nullptr);
    glfwSetCursorEnterCallback(window_, nullptr);
    glfwDestroyWindow(window_);
    window_ = nullptr;
    id_ = 0;
    hasCursorPos_ = false;
    VLK_LOG_DEBUG("Window: destroyed '{}'", config_.title);
}

// ---------------------------------------------------------------------------
// Queries & commands
// ---------------------------------------------------------------------------

bool Window::shouldClose() const {
    // A window that does not exist can no longer keep the application alive.
    if (!window_)
        return true;
    return glfwWindowShouldClose(window_) == GLFW_TRUE;
}

void Window::requestClose() {
    if (window_)
        glfwSetWindowShouldClose(window_, GLFW_TRUE);
}

uint32_t Window::width() const {
    if (!window_)
        return config_.width;
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window_, &width, &height);
    return width > 0 ? static_cast<uint32_t>(width) : 0;
}

uint32_t Window::height() const {
    if (!window_)
        return config_.height;
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window_, &width, &height);
    return height > 0 ? static_cast<uint32_t>(height) : 0;
}

void Window::framebufferSize(uint32_t& width, uint32_t& height) const {
    width = 0;
    height = 0;
    if (!window_)
        return;
    int framebufferWidth = 0;
    int framebufferHeight = 0;
    glfwGetFramebufferSize(window_, &framebufferWidth, &framebufferHeight);
    if (framebufferWidth > 0)
        width = static_cast<uint32_t>(framebufferWidth);
    if (framebufferHeight > 0)
        height = static_cast<uint32_t>(framebufferHeight);
}

const std::string& Window::title() const {
    return config_.title;
}

uint32_t Window::id() const {
    return id_;
}

GLFWwindow* Window::native() const {
    return window_;
}

// ---------------------------------------------------------------------------
// Clipboard (UI-4)
// ---------------------------------------------------------------------------

void Window::setClipboard(const std::string& text) {
    if (!window_)
        return;
    glfwSetClipboardString(window_, text.c_str());
}

std::string Window::getClipboard() const {
    if (!window_)
        return {};
    if (const char* text = glfwGetClipboardString(window_))
        return std::string(text);
    return {};
}

// ---------------------------------------------------------------------------
// GLFW callbacks (every event is published to the global bus)
// ---------------------------------------------------------------------------

void Window::framebufferResizeCallback(GLFWwindow* window, int width, int height) {
    if (Window* self = windowFromGLFW(window))
        EventBus::get().publish(WindowResized{
            self->id_, static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
}

void Window::windowCloseCallback(GLFWwindow* window) {
    if (Window* self = windowFromGLFW(window))
        EventBus::get().publish(WindowClosed{self->id_});
}

void Window::windowIconifyCallback(GLFWwindow* window, int iconified) {
    if (iconified != GLFW_TRUE)
        return; // restoring has no dedicated event
    if (Window* self = windowFromGLFW(window))
        EventBus::get().publish(WindowMinimized{self->id_});
}

void Window::windowFocusCallback(GLFWwindow* window, int focused) {
    if (Window* self = windowFromGLFW(window))
        EventBus::get().publish(WindowFocusChanged{self->id_, focused == GLFW_TRUE});
}

void Window::keyCallback(GLFWwindow* window, int key, int /*scancode*/, int action, int mods) {
    Window* self = windowFromGLFW(window);
    if (!self || key < GLFW_KEY_SPACE || key > GLFW_KEY_LAST)
        return; // GLFW_KEY_UNKNOWN and out-of-range codes are not reported
    const auto code = static_cast<KeyCode>(key);
    switch (action) {
        case GLFW_PRESS:
            EventBus::get().publish(KeyPressed{self->id_, code, mods, false});
            break;
        case GLFW_REPEAT:
            EventBus::get().publish(KeyPressed{self->id_, code, mods, true});
            break;
        case GLFW_RELEASE:
            EventBus::get().publish(KeyReleased{self->id_, code, mods});
            break;
        default:
            break;
    }
}

void Window::charCallback(GLFWwindow* window, unsigned int codepoint) {
    if (Window* self = windowFromGLFW(window))
        EventBus::get().publish(TextTyped{self->id_, static_cast<uint32_t>(codepoint)});
}

void Window::mouseButtonCallback(GLFWwindow* window, int button, int action, int mods) {
    Window* self = windowFromGLFW(window);
    if (!self || button < 0 || button > GLFW_MOUSE_BUTTON_LAST)
        return;
    const auto code = static_cast<MouseButton>(button);
    if (action == GLFW_PRESS)
        EventBus::get().publish(MouseButtonPressed{self->id_, code, mods});
    else if (action == GLFW_RELEASE)
        EventBus::get().publish(MouseButtonReleased{self->id_, code, mods});
}

void Window::cursorPosCallback(GLFWwindow* window, double x, double y) {
    Window* self = windowFromGLFW(window);
    if (!self)
        return;
    double dx = 0.0;
    double dy = 0.0;
    if (self->hasCursorPos_) {
        dx = x - self->lastCursorX_;
        dy = y - self->lastCursorY_;
    }
    self->lastCursorX_ = x;
    self->lastCursorY_ = y;
    self->hasCursorPos_ = true;
    EventBus::get().publish(MouseMoved{self->id_, x, y, dx, dy});
}

void Window::scrollCallback(GLFWwindow* window, double xoffset, double yoffset) {
    if (Window* self = windowFromGLFW(window))
        EventBus::get().publish(MouseScrolled{self->id_, xoffset, yoffset});
}

void Window::cursorEnterCallback(GLFWwindow* window, int entered) {
    if (Window* self = windowFromGLFW(window)) {
        if (entered == GLFW_TRUE)
            EventBus::get().publish(MouseEntered{self->id_});
        else
            EventBus::get().publish(MouseLeft{self->id_});
    }
}

} // namespace vlk
