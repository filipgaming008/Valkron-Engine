// Vulkan Memory Allocator implementation translation unit.
// Only this file defines VMA_IMPLEMENTATION. volk.h must come first so VMA
// sees VOLK_HEADER_VERSION and compiles vmaImportVulkanFunctionsFromVolk.

#include <volk.h>

#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
