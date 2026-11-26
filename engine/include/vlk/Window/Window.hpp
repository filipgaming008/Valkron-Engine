#pragma once

#include "vlk/Core/Defines.hpp"

#include <cstdint>
#include <string>

struct GLFWwindow;

namespace vlk {

/// Description of the window to create.
struct WindowConfig {
    std::string title = "Valkron";
    uint32_t width = 1280;
    uint32_t height = 720;
    bool resizable = true;
    bool maximized = false;
    /// Honored by the renderer through the swapchain present mode (Vulkan);
    /// GLFW swap intervals only apply to GL contexts, which the engine does
    /// not use.
    bool vsync = true;
};

/// A desktop window backed by GLFW. All GLFW use is confined to Window.cpp;
/// every platform event is published to the global EventBus (EventBus::get())
/// with the window's id() attached.
///
/// Lifecycle:
///     Window::initPlatformGLFW();               // once per process
///     window.init(config);
///     while (...) { Window::pollEvents(); ... } // once per frame
///     window.destroy();
///     Window::shutdownPlatformGLFW();           // once per process
class VLK_API Window {
public:
    // GLFW platform lifecycle (call once per process)
    static bool initPlatformGLFW();
    static void shutdownPlatformGLFW();
    static void pollEvents();   // glfwPollEvents

    bool init(const WindowConfig& config);  // create window + install callbacks
    void destroy();
    bool shouldClose() const;
    void requestClose();                    // set the GLFW should-close flag

    uint32_t width() const;       // window size in screen coords
    uint32_t height() const;
    void framebufferSize(uint32_t& width, uint32_t& height) const; // in pixels
    const std::string& title() const;
    uint32_t id() const;          // stable per-window id (1, 2, ... increments per created window)
    GLFWwindow* native() const;   // for the Vulkan renderer (glfwCreateWindowSurface)

    // -- Clipboard (UI-4) ---------------------------------------------------------
    /// System clipboard text exchange (GLFW-backed). Without a native window
    /// (headless) setClipboard is a no-op and getClipboard returns "".
    void setClipboard(const std::string& text);
    std::string getClipboard() const;

    Window() = default;
    ~Window(); // destroys the native window if it is still alive
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

private:
    // GLFW callbacks; each publishes the matching event with id() attached.
    static void framebufferResizeCallback(GLFWwindow* window, int width, int height);
    static void windowCloseCallback(GLFWwindow* window);
    static void windowIconifyCallback(GLFWwindow* window, int iconified);
    static void windowFocusCallback(GLFWwindow* window, int focused);
    static void keyCallback(GLFWwindow* window, int key, int scancode, int action, int mods);
    static void charCallback(GLFWwindow* window, unsigned int codepoint);
    static void mouseButtonCallback(GLFWwindow* window, int button, int action, int mods);
    static void cursorPosCallback(GLFWwindow* window, double x, double y);
    static void scrollCallback(GLFWwindow* window, double xoffset, double yoffset);
    static void cursorEnterCallback(GLFWwindow* window, int entered);

    struct GLFWwindow* window_ = nullptr;
    uint32_t id_ = 0;
    WindowConfig config_;

    // Last cursor position, used to build MouseMoved deltas (the first move
    // reports dx = dy = 0).
    double lastCursorX_ = 0.0;
    double lastCursorY_ = 0.0;
    bool hasCursorPos_ = false;
};

} // namespace vlk
