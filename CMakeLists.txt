cmake_minimum_required(VERSION 3.28)

project(Valkron VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(VALKRON_BUILD_APP "Build the sample application" ON)
option(VALKRON_BUILD_TESTS "Build engine unit tests" ON)
option(VALKRON_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
if(WIN32)
    option(VALKRON_STATIC "Build Valkron as a static library" ON)
else()
    option(VALKRON_STATIC "Build Valkron as a static library" OFF)
endif()

# MSVC conformance: our FOR_EACH serializer macro and std::format usage need
# the conforming preprocessor; NOMINMAX/WIN32_LEAN_AND_MEAN keep windows.h
# from colliding with std::min/std::clamp/glm.
if(MSVC)
    add_compile_options(/Zc:preprocessor /Zc:__cplusplus /utf-8 /permissive- /W3)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_subdirectory(engine)

if(VALKRON_BUILD_APP AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app/CMakeLists.txt")
    add_subdirectory(app)
endif()

if(VALKRON_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
