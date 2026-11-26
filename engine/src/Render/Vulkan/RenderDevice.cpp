#include "RenderDevice.hpp"

#include "vlk/Core/Log.hpp"
#include "vlk/Window/Window.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <array>
#include <string_view>
#include <vector>

namespace vlk {
namespace render {

namespace {

// Not exposed by the Vulkan headers volk includes; spelled out here.
constexpr const char* kValidationLayerName = "VK_LAYER_KHRONOS_validation";

#ifndef NDEBUG

VKAPI_ATTR VkBool32 VKAPI_CALL debugMessageCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT /*messageTypes*/,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void* /*userData*/) {
    const char* message = (data && data->pMessage) ? data->pMessage : "<no message>";
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        VLK_LOG_ERROR("Vulkan validation: {}", message);
    else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        VLK_LOG_WARN("Vulkan validation: {}", message);
    return VK_FALSE;
}

VkDebugUtilsMessengerCreateInfoEXT makeDebugMessengerInfo() {
    VkDebugUtilsMessengerCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    info.pfnUserCallback = &debugMessageCallback;
    return info;
}

bool instanceLayerAvailable(std::string_view layerName) {
    uint32_t count = 0;
    VLK_VK_CHECK(vkEnumerateInstanceLayerProperties(&count, nullptr));
    std::vector<VkLayerProperties> layers(count);
    if (count > 0)
        VLK_VK_CHECK(vkEnumerateInstanceLayerProperties(&count, layers.data()));
    for (const VkLayerProperties& layer : layers)
        if (layerName == layer.layerName)
            return true;
    return false;
}

#endif // NDEBUG

bool deviceExtensionSupported(VkPhysicalDevice device, std::string_view extensionName) {
    uint32_t count = 0;
    VLK_VK_CHECK(vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> extensions(count);
    if (count > 0)
        VLK_VK_CHECK(vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()));
    for (const VkExtensionProperties& extension : extensions)
        if (extensionName == extension.extensionName)
            return true;
    return false;
}

const char* deviceTypeToString(VkPhysicalDeviceType type) {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
        default: return "other";
    }
}

/// Picks the best physical device that supports swapchain, a graphics queue
/// family and a present queue family; discrete beats integrated.
bool pickPhysicalDevice(RenderDevice& context) {
    uint32_t deviceCount = 0;
    VLK_VK_CHECK(vkEnumeratePhysicalDevices(context.instance, &deviceCount, nullptr));
    if (deviceCount == 0) {
        VLK_LOG_ERROR("No Vulkan-capable physical devices found");
        return false;
    }
    std::vector<VkPhysicalDevice> devices(deviceCount);
    VLK_VK_CHECK(vkEnumeratePhysicalDevices(context.instance, &deviceCount, devices.data()));

    VkPhysicalDevice bestDevice = VK_NULL_HANDLE;
    int bestScore = -1;
    uint32_t bestGraphicsFamily = 0;
    uint32_t bestPresentFamily = 0;
    std::string bestName;
    VkPhysicalDeviceType bestType = VK_PHYSICAL_DEVICE_TYPE_OTHER;

    for (VkPhysicalDevice device : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(device, &properties);

        if (!deviceExtensionSupported(device, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
            continue;

        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, families.data());

        uint32_t graphicsFamily = UINT32_MAX;
        for (uint32_t family = 0; family < familyCount; ++family) {
            if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
                graphicsFamily = family;
                break;
            }
        }
        if (graphicsFamily == UINT32_MAX)
            continue;

        // Prefer the graphics family when it can also present (keeps the
        // swapchain in exclusive sharing mode).
        uint32_t presentFamily = UINT32_MAX;
        VkBool32 graphicsPresents = VK_FALSE;
        VLK_VK_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(device, graphicsFamily, context.surface, &graphicsPresents));
        if (graphicsPresents == VK_TRUE) {
            presentFamily = graphicsFamily;
        } else {
            for (uint32_t family = 0; family < familyCount; ++family) {
                if (family == graphicsFamily)
                    continue;
                VkBool32 supported = VK_FALSE;
                VLK_VK_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(device, family, context.surface, &supported));
                if (supported == VK_TRUE) {
                    presentFamily = family;
                    break;
                }
            }
        }
        if (presentFamily == UINT32_MAX)
            continue;

        int score = 0;
        if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
            score = 1000;
        else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
            score = 100;

        if (score > bestScore) {
            bestScore = score;
            bestDevice = device;
            bestGraphicsFamily = graphicsFamily;
            bestPresentFamily = presentFamily;
            bestName = properties.deviceName;
            bestType = properties.deviceType;
        }
    }

    if (bestDevice == VK_NULL_HANDLE) {
        VLK_LOG_ERROR("No physical device supports graphics + presentation + swapchain");
        return false;
    }

    context.physicalDevice = bestDevice;
    context.graphicsFamily = bestGraphicsFamily;
    context.presentFamily = bestPresentFamily;
    context.gpuName = bestName;

    VLK_LOG_INFO("Selected GPU '{}' ({}), graphics family {}, present family {}",
                 bestName, deviceTypeToString(bestType), bestGraphicsFamily, bestPresentFamily);
    return true;
}

} // namespace

// -- RenderDevice -------------------------------------------------------------

bool RenderDevice::init(Window& window) {
    // Loader: resolves the global Vulkan entry points.
    VkResult loaderResult = volkInitialize();
    if (loaderResult != VK_SUCCESS) {
        VLK_LOG_ERROR("Failed to initialize the Vulkan loader: {}", resultToString(loaderResult));
        return false;
    }

    // Instance: extensions come from GLFW; debug builds add validation when
    // the KHRONOS layer is installed.
    uint32_t glfwExtensionCount = 0;
    const char** glfwExtensions = glfwGetRequiredInstanceExtensions(&glfwExtensionCount);
    if (!glfwExtensions || glfwExtensionCount == 0) {
        VLK_LOG_ERROR("GLFW reports no Vulkan instance extensions; window surface creation is unsupported");
        return false;
    }
    std::vector<const char*> extensions(glfwExtensions, glfwExtensions + glfwExtensionCount);

    std::vector<const char*> layers;
#ifndef NDEBUG
    if (instanceLayerAvailable(kValidationLayerName)) {
        layers.push_back(kValidationLayerName);
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        validationEnabled = true;
    } else {
        VLK_LOG_WARN("Vulkan validation layer '{}' not available; running without validation",
                     kValidationLayerName);
    }
#endif

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = VLK_ENGINE_NAME;
    appInfo.applicationVersion = VK_MAKE_API_VERSION(0, VLK_VERSION_MAJOR, VLK_VERSION_MINOR, VLK_VERSION_PATCH);
    appInfo.pEngineName = VLK_ENGINE_NAME;
    appInfo.engineVersion = VK_MAKE_API_VERSION(0, VLK_VERSION_MAJOR, VLK_VERSION_MINOR, VLK_VERSION_PATCH);
    appInfo.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo instanceInfo{};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pApplicationInfo = &appInfo;
    instanceInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    instanceInfo.ppEnabledExtensionNames = extensions.data();
    instanceInfo.enabledLayerCount = static_cast<uint32_t>(layers.size());
    instanceInfo.ppEnabledLayerNames = layers.data();

#ifndef NDEBUG
    // Chained into instance creation so vkCreateInstance/vkDestroyInstance get
    // validated too; reused for the runtime messenger below.
    VkDebugUtilsMessengerCreateInfoEXT debugInfo = makeDebugMessengerInfo();
    if (validationEnabled)
        instanceInfo.pNext = &debugInfo;
#endif

    VLK_VK_CHECK(vkCreateInstance(&instanceInfo, nullptr, &instance));
    volkLoadInstance(instance);

#ifndef NDEBUG
    if (validationEnabled)
        VLK_VK_CHECK(vkCreateDebugUtilsMessengerEXT(instance, &debugInfo, nullptr, &debugMessenger));
#endif

    // Surface: GLFW handles the platform-specific bits.
    VkSurfaceKHR surfaceHandle = VK_NULL_HANDLE;
    VkResult surfaceResult = glfwCreateWindowSurface(instance, window.native(), nullptr, &surfaceHandle);
    if (surfaceResult != VK_SUCCESS) {
        VLK_LOG_ERROR("Failed to create the Vulkan window surface: {}", resultToString(surfaceResult));
        shutdown();
        return false;
    }
    surface = surfaceHandle;

    // Physical device.
    if (!pickPhysicalDevice(*this))
        return false;

    // Logical device: one queue per used family, swapchain extension on.
    float queuePriority = 1.0f;
    std::array<VkDeviceQueueCreateInfo, 2> queueInfos{};
    uint32_t queueInfoCount = 0;

    VkDeviceQueueCreateInfo& graphicsQueueInfo = queueInfos[queueInfoCount++];
    graphicsQueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    graphicsQueueInfo.queueFamilyIndex = graphicsFamily;
    graphicsQueueInfo.queueCount = 1;
    graphicsQueueInfo.pQueuePriorities = &queuePriority;

    if (presentFamily != graphicsFamily) {
        VkDeviceQueueCreateInfo& presentQueueInfo = queueInfos[queueInfoCount++];
        presentQueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        presentQueueInfo.queueFamilyIndex = presentFamily;
        presentQueueInfo.queueCount = 1;
        presentQueueInfo.pQueuePriorities = &queuePriority;
    }

    const char* deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkPhysicalDeviceFeatures deviceFeatures{};
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = queueInfoCount;
    deviceInfo.pQueueCreateInfos = queueInfos.data();
    deviceInfo.pEnabledFeatures = &deviceFeatures;
    deviceInfo.enabledExtensionCount = 1;
    deviceInfo.ppEnabledExtensionNames = deviceExtensions;

    VLK_VK_CHECK(vkCreateDevice(physicalDevice, &deviceInfo, nullptr, &device));
    volkLoadDevice(device);

    vkGetDeviceQueue(device, graphicsFamily, 0, &graphicsQueue);
    vkGetDeviceQueue(device, presentFamily, 0, &presentQueue);

    // VMA: wire the allocator to the volk-resolved function tables.
    VmaAllocatorCreateInfo allocatorInfo{};
    allocatorInfo.flags = 0;
    allocatorInfo.physicalDevice = physicalDevice;
    allocatorInfo.device = device;
    allocatorInfo.preferredLargeHeapBlockSize = 0;
    allocatorInfo.pAllocationCallbacks = nullptr;
    allocatorInfo.instance = instance;
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_3;

    VmaVulkanFunctions vulkanFunctions{};
    VLK_VK_CHECK(vmaImportVulkanFunctionsFromVolk(&allocatorInfo, &vulkanFunctions));
    allocatorInfo.pVulkanFunctions = &vulkanFunctions;

    VLK_VK_CHECK(vmaCreateAllocator(&allocatorInfo, &allocator));

    VLK_LOG_INFO("Vulkan context ready (validation {}, GPU '{}')",
                 validationEnabled ? "on" : "off", gpuName);
    return true;
}

void RenderDevice::shutdown() {
    if (allocator != VK_NULL_HANDLE) {
        vmaDestroyAllocator(allocator);
        allocator = VK_NULL_HANDLE;
    }
    if (surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance, surface, nullptr);
        surface = VK_NULL_HANDLE;
    }
    if (debugMessenger != VK_NULL_HANDLE) {
        vkDestroyDebugUtilsMessengerEXT(instance, debugMessenger, nullptr);
        debugMessenger = VK_NULL_HANDLE;
    }
    if (device != VK_NULL_HANDLE) {
        vkDestroyDevice(device, nullptr);
        device = VK_NULL_HANDLE;
    }
    if (instance != VK_NULL_HANDLE) {
        vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
    }
    physicalDevice = VK_NULL_HANDLE;
    graphicsQueue = VK_NULL_HANDLE;
    presentQueue = VK_NULL_HANDLE;
    validationEnabled = false;
}

} // namespace render
} // namespace vlk
