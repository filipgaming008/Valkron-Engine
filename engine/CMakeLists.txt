# ---------------------------------------------------------------------------
# Valkron engine — shared library
# ---------------------------------------------------------------------------

find_package(Vulkan REQUIRED)

add_library(Valkron SHARED)
add_library(Valkron::Valkron ALIAS Valkron)

target_compile_features(Valkron PUBLIC cxx_std_23)

target_include_directories(Valkron PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

target_compile_definitions(Valkron PRIVATE VLK_BUILD)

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
target_include_directories(vlk_stb INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/stb")

# cgltf (glTF loader; implementation compiled in engine sources)
add_library(vlk_cgltf INTERFACE)
target_include_directories(vlk_cgltf INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/cgltf")

# nlohmann/json (single header)
add_library(vlk_json INTERFACE)
target_include_directories(vlk_json INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/json")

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
find_library(MA_DL_LIB dl REQUIRED)
target_link_libraries(vlk_miniaudio PUBLIC pthread "${MA_DL_LIB}" m)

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
        Jolt::Jolt
)
