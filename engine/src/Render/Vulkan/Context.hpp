#pragma once

// Compatibility header: the render Context struct moved to RenderDevice.hpp
// during the phase-2 renderer split (instance, device, surface, allocator,
// queue families are all render::RenderDevice now). This header keeps the
// Vulkan include set + VLK_VK_CHECK available for the few TUs that still
// include it directly (src/UI/UIRenderer.cpp); new code should include
// RenderDevice.hpp instead.
#include "VkResult.hpp"
#include "vlk/Core/Defines.hpp"

#include <vk_mem_alloc.h>
