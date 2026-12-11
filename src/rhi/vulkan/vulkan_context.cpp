// Vulkan 后端：上下文实现（实例、调试信使、设备选择、队列）。
// 适配自早期 gfx 模块的 VulkanInstance/VulkanDevice。

#include "vulkan_internal.hpp"

#include <cstring>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "ow/log.hpp"
#include "ow_engine.hpp"

namespace ow::rhi::vulkan_backend {
namespace {

constexpr const char* VALIDATION_LAYER_NAME = "VK_LAYER_KHRONOS_validation";

bool isValidationLayerAvailable() {
    std::uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (const VkLayerProperties& layer : layers) {
        if (std::strcmp(layer.layerName, VALIDATION_LAYER_NAME) == 0) {
            return true;
        }
    }
    return false;
}

// 调试信使回调：error 计数并记录，warning 仅记录
VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT* callback_data, void* user_data) {
    (void)types;
    auto* errors = static_cast<std::atomic<std::uint32_t>*>(user_data);
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        errors->fetch_add(1, std::memory_order_relaxed);
        OW_LOG_ERROR("[Vulkan] {}", callback_data->pMessage);
    } else {
        OW_LOG_WARN("[Vulkan] {}", callback_data->pMessage);
    }
    return VK_FALSE;
}

struct FamilyChoice {
    std::uint32_t graphics = 0;
    std::uint32_t present = 0;
    bool same = false;
};

// 选取队列族：优先同一族兼顾图形 + 呈现；否则分别选取
std::optional<FamilyChoice> chooseFamilies(VkPhysicalDevice physical, VkSurfaceKHR surface) {
    std::uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());

    for (std::uint32_t i = 0; i < count; ++i) {
        if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
            continue;
        }
        VkBool32 present_support = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(physical, i, surface, &present_support);
        if (present_support == VK_TRUE) {
            return FamilyChoice{i, i, true};
        }
    }

    std::optional<std::uint32_t> graphics;
    std::optional<std::uint32_t> present;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!graphics && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
            graphics = i;
        }
        VkBool32 present_support = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(physical, i, surface, &present_support);
        if (!present && present_support == VK_TRUE) {
            present = i;
        }
    }
    if (!graphics || !present) {
        return std::nullopt;
    }
    return FamilyChoice{*graphics, *present, false};
}

bool supportsDeviceExtension(VkPhysicalDevice physical, const char* name) {
    std::uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data());
    for (const VkExtensionProperties& extension : extensions) {
        if (std::strcmp(extension.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

int scoreDevice(const VkPhysicalDeviceProperties& properties, bool queue_combined) {
    int score = 0;
    switch (properties.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            score += 1000;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            score += 500;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            score += 100;
            break;
        default:
            break;
    }
    if (queue_combined) {
        score += 50;
    }
    return score;
}

const char* deviceTypeName(VkPhysicalDeviceType type) noexcept {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return "独立显卡";
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return "集成显卡";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            return "虚拟显卡";
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return "CPU";
        default:
            return "其他";
    }
}

} // namespace

Context::Context(void* native_window, bool enable_validation,
                 std::uint32_t requested_sample_count) {
    // 1. 实例（API 1.3 基线 + 平台扩展 + 可选验证层）
    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "OverWriteEngine";
    app_info.applicationVersion =
        VK_MAKE_API_VERSION(0, OW_VERSION_MAJOR, OW_VERSION_MINOR, OW_VERSION_PATCH);
    app_info.pEngineName = "OverWriteEngine";
    app_info.engineVersion =
        VK_MAKE_API_VERSION(0, OW_VERSION_MAJOR, OW_VERSION_MINOR, OW_VERSION_PATCH);
    app_info.apiVersion = VK_API_VERSION_1_3;

    std::uint32_t extension_count = 0;
    const char* const* platform_extensions = SDL_Vulkan_GetInstanceExtensions(&extension_count);
    if (platform_extensions == nullptr) {
        throw std::runtime_error(std::format("查询 Vulkan 平台扩展失败：{}", SDL_GetError()));
    }
    std::vector<const char*> extensions(platform_extensions, platform_extensions + extension_count);

    const bool validation_enabled = enable_validation && isValidationLayerAvailable();
    if (enable_validation && !validation_enabled) {
        OW_LOG_WARN("验证层 {} 不可用，已降级为关闭验证", VALIDATION_LAYER_NAME);
    }

    const char* const layer_names[] = {VALIDATION_LAYER_NAME};
    VkDebugUtilsMessengerCreateInfoEXT messenger_info{};
    if (validation_enabled) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        messenger_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        messenger_info.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                     VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                     VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        messenger_info.pfnUserCallback = &debugCallback;
        messenger_info.pUserData = &validation_errors_;
    }

    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.pApplicationInfo = &app_info;
    create_info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    create_info.ppEnabledExtensionNames = extensions.data();
    if (validation_enabled) {
        create_info.enabledLayerCount = 1;
        create_info.ppEnabledLayerNames = layer_names;
        create_info.pNext = &messenger_info;
    }

    VkResult result = vkCreateInstance(&create_info, nullptr, &instance_);
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::format("Vulkan 实例创建失败：{}", vkResultName(result)));
    }

    if (validation_enabled) {
        auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
        destroy_debug_messenger_ = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"));
        if (create_messenger == nullptr || destroy_debug_messenger_ == nullptr ||
            create_messenger(instance_, &messenger_info, nullptr, &debug_messenger_) != VK_SUCCESS) {
            destroy_debug_messenger_ = nullptr;
            debug_messenger_ = VK_NULL_HANDLE;
            OW_LOG_WARN("调试信使创建失败，验证消息将不可见");
        }
    }

    // 2. 窗口表面
    if (native_window == nullptr) {
        throw std::runtime_error("Vulkan 后端需要原生窗口句柄");
    }
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(native_window), instance_, nullptr,
                                  &surface_)) {
        throw std::runtime_error(std::format("Vulkan 表面创建失败：{}", SDL_GetError()));
    }

    // 3. 物理设备选择（基线：Vulkan 1.3 + 交换链扩展 + 动态渲染 + 队列族）
    std::uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance_, &device_count, nullptr);
    if (device_count == 0) {
        throw std::runtime_error("未找到支持 Vulkan 的物理设备");
    }
    std::vector<VkPhysicalDevice> candidates(device_count);
    vkEnumeratePhysicalDevices(instance_, &device_count, candidates.data());

    VkPhysicalDevice best_physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties best_properties{};
    FamilyChoice best_families{};
    int best_score = -1;

    for (VkPhysicalDevice candidate : candidates) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3 ||
            !supportsDeviceExtension(candidate, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            continue;
        }
        const auto families = chooseFamilies(candidate, surface_);
        if (!families) {
            continue;
        }

        VkPhysicalDeviceVulkan13Features features13{};
        features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &features13;
        vkGetPhysicalDeviceFeatures2(candidate, &features2);
        if (features13.dynamicRendering != VK_TRUE) {
            continue;
        }

        const int score = scoreDevice(properties, families->same);
        if (score > best_score) {
            best_score = score;
            best_physical = candidate;
            best_properties = properties;
            best_families = *families;
        }
    }

    if (best_physical == VK_NULL_HANDLE) {
        throw std::runtime_error("找不到满足引擎基线的物理设备（需要 Vulkan 1.3 + 交换链 + 动态渲染）");
    }

    physical_device_ = best_physical;
    graphics_family_ = best_families.graphics;
    present_family_ = best_families.present;
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &memory_properties_);

    VkPhysicalDeviceFeatures supported_features{};
    vkGetPhysicalDeviceFeatures(physical_device_, &supported_features);
    sampler_anisotropy_supported_ = supported_features.samplerAnisotropy == VK_TRUE;
    max_sampler_anisotropy_ = best_properties.limits.maxSamplerAnisotropy;

    // MSAA：默认 4x；向下取整到 2 的幂，并检查颜色/深度附件是否都支持
    std::uint32_t target = requested_sample_count == 0 ? 4 : requested_sample_count;
    if (target > 8) {
        target = 8;
    }
    while (target > 1 && (target & (target - 1)) != 0) {
        target &= target - 1;
    }
    const VkSampleCountFlags supported_samples =
        best_properties.limits.framebufferColorSampleCounts &
        best_properties.limits.framebufferDepthSampleCounts;
    while (target > 1 && (supported_samples & target) == 0) {
        target >>= 1;
    }
    sample_count_ = static_cast<VkSampleCountFlagBits>(target);

    // 4. 逻辑设备（队列去重 + 动态渲染特性 + 交换链扩展）
    const float queue_priority = 1.0f;
    VkDeviceQueueCreateInfo queue_create_infos[2]{};
    std::uint32_t queue_count = 0;

    queue_create_infos[queue_count].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_create_infos[queue_count].queueFamilyIndex = graphics_family_;
    queue_create_infos[queue_count].queueCount = 1;
    queue_create_infos[queue_count].pQueuePriorities = &queue_priority;
    ++queue_count;

    if (graphics_family_ != present_family_) {
        queue_create_infos[queue_count].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_create_infos[queue_count].queueFamilyIndex = present_family_;
        queue_create_infos[queue_count].queueCount = 1;
        queue_create_infos[queue_count].pQueuePriorities = &queue_priority;
        ++queue_count;
    }

    // 硬件光追：扩展 + 特性齐全才启用；缺失时引擎其余功能不受影响
    bool rt_supported =
        supportsDeviceExtension(physical_device_, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
        supportsDeviceExtension(physical_device_, VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
        supportsDeviceExtension(physical_device_, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) &&
        supportsDeviceExtension(physical_device_,
                                VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as_features{};
    as_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR ray_query_features{};
    ray_query_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    as_features.pNext = &ray_query_features;
    VkPhysicalDeviceVulkan12Features query_features12{};
    query_features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    query_features12.pNext = &as_features;
    VkPhysicalDeviceFeatures2 query_features{};
    query_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    query_features.pNext = &query_features12;
    vkGetPhysicalDeviceFeatures2(physical_device_, &query_features);
    rt_supported = rt_supported && as_features.accelerationStructure == VK_TRUE &&
                   ray_query_features.rayQuery == VK_TRUE &&
                   query_features12.bufferDeviceAddress == VK_TRUE;

    VkPhysicalDeviceVulkan12Features enabled_features12{};
    enabled_features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    enabled_features12.drawIndirectCount = VK_TRUE;
    enabled_features12.bufferDeviceAddress = rt_supported ? VK_TRUE : VK_FALSE;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR enabled_as_features{};
    enabled_as_features.sType =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    enabled_as_features.accelerationStructure = rt_supported ? VK_TRUE : VK_FALSE;
    VkPhysicalDeviceRayQueryFeaturesKHR enabled_ray_query_features{};
    enabled_ray_query_features.sType =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    enabled_ray_query_features.rayQuery = rt_supported ? VK_TRUE : VK_FALSE;
    enabled_features12.pNext = rt_supported ? &enabled_as_features : nullptr;
    enabled_as_features.pNext = rt_supported ? &enabled_ray_query_features : nullptr;

    VkPhysicalDeviceVulkan13Features enabled_features{};
    enabled_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    enabled_features.pNext = &enabled_features12;
    enabled_features.dynamicRendering = VK_TRUE;

    std::vector<const char*> device_extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    if (rt_supported) {
        device_extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        device_extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        device_extensions.push_back(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
        device_extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    }

    VkPhysicalDeviceFeatures enabled_features10{};
    enabled_features10.multiDrawIndirect = VK_TRUE;
    enabled_features10.samplerAnisotropy =
        sampler_anisotropy_supported_ ? VK_TRUE : VK_FALSE;

    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.pNext = &enabled_features;
    device_info.pEnabledFeatures = &enabled_features10;
    device_info.queueCreateInfoCount = queue_count;
    device_info.pQueueCreateInfos = queue_create_infos;
    device_info.enabledExtensionCount = static_cast<std::uint32_t>(device_extensions.size());
    device_info.ppEnabledExtensionNames = device_extensions.data();

    result = vkCreateDevice(physical_device_, &device_info, nullptr, &device_);
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::format("逻辑设备创建失败：{}", vkResultName(result)));
    }

    vkGetDeviceQueue(device_, graphics_family_, 0, &graphics_queue_);
    vkGetDeviceQueue(device_, present_family_, 0, &present_queue_);

    if (rt_supported) {
        ray_tracing_api_.create_acceleration_structure =
            reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
                vkGetDeviceProcAddr(device_, "vkCreateAccelerationStructureKHR"));
        ray_tracing_api_.destroy_acceleration_structure =
            reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
                vkGetDeviceProcAddr(device_, "vkDestroyAccelerationStructureKHR"));
        ray_tracing_api_.get_build_sizes =
            reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
                vkGetDeviceProcAddr(device_, "vkGetAccelerationStructureBuildSizesKHR"));
        ray_tracing_api_.cmd_build =
            reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
                vkGetDeviceProcAddr(device_, "vkCmdBuildAccelerationStructuresKHR"));
        ray_tracing_api_.get_device_address =
            reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
                vkGetDeviceProcAddr(device_, "vkGetAccelerationStructureDeviceAddressKHR"));
        ray_tracing_api_.get_buffer_address =
            reinterpret_cast<PFN_vkGetBufferDeviceAddressKHR>(
                vkGetDeviceProcAddr(device_, "vkGetBufferDeviceAddressKHR"));
        ray_tracing_supported_ =
            ray_tracing_api_.create_acceleration_structure != nullptr &&
            ray_tracing_api_.destroy_acceleration_structure != nullptr &&
            ray_tracing_api_.get_build_sizes != nullptr &&
            ray_tracing_api_.cmd_build != nullptr &&
            ray_tracing_api_.get_device_address != nullptr &&
            ray_tracing_api_.get_buffer_address != nullptr;
    }

    OW_LOG_INFO("Vulkan 后端就绪：{}（{}，Vulkan {}.{}.{}，验证层{}，MSAA {}x）",
                best_properties.deviceName, deviceTypeName(best_properties.deviceType),
                VK_VERSION_MAJOR(best_properties.apiVersion),
                VK_VERSION_MINOR(best_properties.apiVersion),
                VK_VERSION_PATCH(best_properties.apiVersion),
                validation_enabled ? "开启" : "关闭", static_cast<int>(sample_count_));
}

Context::~Context() {
    if (device_ != VK_NULL_HANDLE) {
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_ != VK_NULL_HANDLE) {
        SDL_Vulkan_DestroySurface(instance_, surface_, nullptr);
    }
    if (debug_messenger_ != VK_NULL_HANDLE && destroy_debug_messenger_ != nullptr) {
        destroy_debug_messenger_(instance_, debug_messenger_, nullptr);
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
    }
}

VkInstance Context::instance() const noexcept {
    return instance_;
}

VkPhysicalDevice Context::physicalDevice() const noexcept {
    return physical_device_;
}

VkDevice Context::device() const noexcept {
    return device_;
}

VkSurfaceKHR Context::surface() const noexcept {
    return surface_;
}

std::uint32_t Context::graphicsFamily() const noexcept {
    return graphics_family_;
}

std::uint32_t Context::presentFamily() const noexcept {
    return present_family_;
}

VkQueue Context::graphicsQueue() const noexcept {
    return graphics_queue_;
}

VkQueue Context::presentQueue() const noexcept {
    return present_queue_;
}

std::uint32_t Context::validationErrorCount() const noexcept {
    return validation_errors_.load(std::memory_order_relaxed);
}

void Context::trackMemoryAllocate(VkDeviceMemory memory, std::uint64_t bytes) {
    std::lock_guard<std::mutex> lock(memory_mutex_);
    memory_sizes_[memory] = bytes;
    allocated_memory_bytes_.fetch_add(bytes, std::memory_order_relaxed);
}

void Context::trackMemoryFree(VkDeviceMemory memory) {
    std::lock_guard<std::mutex> lock(memory_mutex_);
    const auto it = memory_sizes_.find(memory);
    if (it == memory_sizes_.end()) {
        return;
    }
    allocated_memory_bytes_.fetch_sub(it->second, std::memory_order_relaxed);
    memory_sizes_.erase(it);
}

std::uint32_t Context::findMemoryType(std::uint32_t type_bits,
                                      VkMemoryPropertyFlags properties) const {
    for (std::uint32_t i = 0; i < memory_properties_.memoryTypeCount; ++i) {
        if ((type_bits & (1U << i)) != 0 &&
            (memory_properties_.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    throw std::runtime_error("找不到满足要求的内存类型");
}

} // namespace ow::rhi::vulkan_backend
