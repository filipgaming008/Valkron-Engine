#pragma once

// ---------------------------------------------------------------------------
// Platform & export definitions
// ---------------------------------------------------------------------------

#if defined(_WIN32)
    #define VLK_PLATFORM_WINDOWS 1
#elif defined(__linux__)
    #define VLK_PLATFORM_LINUX 1
#elif defined(__APPLE__)
    #define VLK_PLATFORM_MACOS 1
#else
    #error "Unsupported platform"
#endif

#if defined(_MSC_VER)
    #define VLK_COMPILER_MSVC 1
#elif defined(__clang__)
    #define VLK_COMPILER_CLANG 1
#elif defined(__GNUC__)
    #define VLK_COMPILER_GCC 1
#endif

// Static builds carry no export machinery: VLK_API vanishes.
#if defined(VLK_STATIC_BUILD)
    #define VLK_API
#elif defined(_WIN32)
    #if defined(VLK_BUILD)
        #define VLK_API __declspec(dllexport)
    #else
        #define VLK_API __declspec(dllimport)
    #endif
#else
    #define VLK_API __attribute__((visibility("default")))
#endif

#define VLK_VERSION_MAJOR 0
#define VLK_VERSION_MINOR 1
#define VLK_VERSION_PATCH 0
#define VLK_VERSION_STRING "0.1.0"

#define VLK_ENGINE_NAME "Valkron"
