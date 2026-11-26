# ---------------------------------------------------------------------------
# Valkron engine — shared or static library (VALKRON_STATIC)
# ---------------------------------------------------------------------------

# Only Vulkan headers are needed: the loader (volk) resolves everything at
# runtime, so the full SDK is optional. CI runners don't ship one, so fall back
# to Khronos' Vulkan-Headers when find_package fails.
find_package(Vulkan QUIET)
if(NOT Vulkan_FOUND)
    message(STATUS "Vulkan SDK not found - fetching Vulkan-Headers")
    include(FetchContent)
    FetchContent_Declare(
        vulkanheaders
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG        v1.4.369
    )
    FetchContent_MakeAvailable(vulkanheaders)
    set(Vulkan_FOUND TRUE)
endif()

if(VALKRON_STATIC)
    set(VLK_LIB_TYPE STATIC)
else()
    set(VLK_LIB_TYPE SHARED)
endif()

add_library(Valkron ${VLK_LIB_TYPE})
add_library(Valkron::Valkron ALIAS Valkron)

target_compile_features(Valkron PUBLIC cxx_std_23)

# Vulkan clip space: glm projection matrices map depth to [0, 1] so every glm
# user (engine, app, tests) agrees with the renderer's depth range and clear.
target_compile_definitions(Valkron PUBLIC GLM_FORCE_DEPTH_ZERO_TO_ONE)

target_include_directories(Valkron PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_compile_definitions(Valkron PRIVATE VLK_BUILD)
if(VALKRON_STATIC)
    # Consumers must also drop the dllimport/export machinery.
    target_compile_definitions(Valkron PUBLIC VLK_STATIC_BUILD)
endif()

file(GLOB_RECURSE VLK_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
# Third-party implementation TUs belong to their own static libs (vlk_vma).
list(FILTER VLK_SOURCES EXCLUDE REGEX ".*/src/ThirdParty/.*")
target_sources(Valkron PRIVATE ${VLK_SOURCES})

if(MSVC)
    target_compile_options(Valkron PRIVATE /W3)
else()
    target_compile_options(Valkron PRIVATE -Wall -Wextra -Wpedantic)
    if(VALKRON_WARNINGS_AS_ERRORS)
        target_compile_options(Valkron PRIVATE -Werror)
    endif()
endif()

# ---------------------------------------------------------------------------
# Third-party dependencies
# ---------------------------------------------------------------------------

# GLFW (windowing + Vulkan surface creation)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(vendor/glfw)

# GLM (math)
add_subdirectory(vendor/glm)

# stb (header-only image loaders)
add_library(vlk_stb INTERFACE)
target_include_directories(vlk_stb SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/stb")

# cgltf (glTF loader; implementation compiled here)
add_library(vlk_cgltf STATIC src/ThirdParty/cgltf_impl.cpp)
target_include_directories(vlk_cgltf SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendor/cgltf")

# nlohmann/json (single header)
add_library(vlk_json INTERFACE)
target_include_directories(vlk_json SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/json")

# volk (Vulkan loader; Vulkan is resolved dynamically at runtime)
add_library(vlk_volk STATIC vendor/volk/volk.c)
target_include_directories(vlk_volk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendor/volk")
target_compile_definitions(vlk_volk PUBLIC VOLK_STATIC_DEFINE)
target_link_libraries(vlk_volk PUBLIC Vulkan::Headers)

# Vulkan Memory Allocator (implementation compiled here)
add_library(vlk_vma STATIC "${CMAKE_CURRENT_SOURCE_DIR}/src/ThirdParty/vma_impl.cpp")
target_include_directories(vlk_vma PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendor/vma/include")
target_link_libraries(vlk_vma PUBLIC vlk_volk)

# miniaudio (implementation compiled here; Linux backends need dl/pthread)
add_library(vlk_miniaudio STATIC "${CMAKE_CURRENT_SOURCE_DIR}/src/ThirdParty/miniaudio_impl.cpp")
target_include_directories(vlk_miniaudio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendor/miniaudio")
if(UNIX)
    find_library(MA_DL_LIB dl REQUIRED)
    target_link_libraries(vlk_miniaudio PUBLIC pthread "${MA_DL_LIB}" m)
endif()

# Lua 5.4 (vendored sources; excludes the standalone interpreter mains)
file(GLOB VLK_LUA_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/lua/*.c")
list(FILTER VLK_LUA_SOURCES EXCLUDE REGEX "/(lua|luac|onelua|linit|ltoplevel)\\.c$")
add_library(vlk_lua STATIC ${VLK_LUA_SOURCES})
target_include_directories(vlk_lua SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/lua"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/lua_shim"  # our <lua.hpp> shim shadows system Lua
)
if(UNIX)
    find_library(LUA_M_LIB m REQUIRED)
    target_link_libraries(vlk_lua PUBLIC "${LUA_M_LIB}")
endif()

# sol2 (header-only C++ bindings)
add_library(vlk_sol2 INTERFACE)
target_include_directories(vlk_sol2 SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/sol2/include")
target_link_libraries(vlk_sol2 INTERFACE vlk_lua)

# Dear ImGui (docking branch) + Vulkan/GLFW backends
add_library(vlk_imgui STATIC
    vendor/imgui/imgui.cpp
    vendor/imgui/imgui_draw.cpp
    vendor/imgui/imgui_tables.cpp
    vendor/imgui/imgui_widgets.cpp
    vendor/imgui/backends/imgui_impl_glfw.cpp
    vendor/imgui/backends/imgui_impl_vulkan.cpp
    vendor/imguizmo/src/ImGuizmo.cpp
)
target_include_directories(vlk_imgui SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/imgui"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/imgui/backends"
)
target_compile_definitions(vlk_imgui PUBLIC
    ImDrawIdx=unsigned          # 16-bit indices default; Vulkan backend warns otherwise
    IMGUI_IMPL_VULKAN_USE_VOLK  # backend resolves Vulkan functions through volk
)
# imgui_impl_glfw.cpp doesn't define GLFW_INCLUDE_NONE (imgui expects the app
# to do it; the engine TUs do) and pulls in GL/gl.h by default, which CI
# machines don't have. PRIVATE: glfw's own build forbids header-option macros,
# and engine sources manage their own defines.
target_compile_definitions(vlk_imgui PRIVATE GLFW_INCLUDE_NONE)
target_link_libraries(vlk_imgui PUBLIC vlk_volk glfw)

# Jolt Physics (vendored; Jolt.cmake defines the static target itself).
# It resets CMAKE_CXX_STANDARD to 17 for its own sources — save/restore ours.
set(VLK_CXX_STANDARD_SAVE "${CMAKE_CXX_STANDARD}")
set(PHYSICS_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/vendor/jolt")
include("${CMAKE_CURRENT_SOURCE_DIR}/vendor/jolt/Jolt/Jolt.cmake")
set(CMAKE_CXX_STANDARD "${VLK_CXX_STANDARD_SAVE}")

target_link_libraries(Valkron
    PUBLIC
        glm::glm
    PRIVATE
        glfw
        vlk_stb
        vlk_cgltf
        vlk_json
        vlk_volk
        vlk_vma
        vlk_miniaudio
        vlk_sol2
        vlk_imgui
        Jolt::Jolt
)
