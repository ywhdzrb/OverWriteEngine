// Vulkan 后端内部结构（不对外暴露）。
// Context：实例/调试信使/物理与逻辑设备/队列；Swapchain：帧交换与深度附件。
// 适配自早期 gfx 模块的 VulkanInstance/VulkanDevice/Swapchain（2026-10-17 RHI 重构）。

#pragma once

#include <array>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <cstdint>
#include <vector>

#include <vulkan/vulkan.h>

#include "ow/rhi/rhi.hpp"

namespace ow::rhi::vulkan_backend {

// VkResult 符号名（日志与异常用）
inline const char* vkResultName(VkResult result) noexcept {
    switch (result) {
        case VK_SUCCESS:
            return "VK_SUCCESS";
        case VK_NOT_READY:
            return "VK_NOT_READY";
        case VK_TIMEOUT:
            return "VK_TIMEOUT";
        case VK_INCOMPLETE:
            return "VK_INCOMPLETE";
        case VK_ERROR_OUT_OF_HOST_MEMORY:
            return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED:
            return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST:
            return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED:
            return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT:
            return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT:
            return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT:
            return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER:
            return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS:
            return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_FORMAT_NOT_SUPPORTED:
            return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        case VK_ERROR_SURFACE_LOST_KHR:
            return "VK_ERROR_SURFACE_LOST_KHR";
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR:
            return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
        case VK_SUBOPTIMAL_KHR:
            return "VK_SUBOPTIMAL_KHR";
        case VK_ERROR_OUT_OF_DATE_KHR:
            return "VK_ERROR_OUT_OF_DATE_KHR";
        case VK_ERROR_INCOMPATIBLE_DISPLAY_KHR:
            return "VK_ERROR_INCOMPATIBLE_DISPLAY_KHR";
        case VK_ERROR_VALIDATION_FAILED_EXT:
            return "VK_ERROR_VALIDATION_FAILED_EXT";
        default:
            return "VK_RESULT_UNKNOWN";
    }
}

// Vulkan 上下文：实例、调试信使、物理/逻辑设备、队列
// VK_KHR_acceleration_structure / ray_query 函数入口（仅后端内部使用）
struct RayTracingApi {
    PFN_vkCreateAccelerationStructureKHR create_acceleration_structure = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroy_acceleration_structure = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR get_build_sizes = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR cmd_build = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR get_device_address = nullptr;
    PFN_vkGetBufferDeviceAddressKHR get_buffer_address = nullptr;
};

class Context {
public:
    // native_window：SDL_Window*；requested_sample_count：0 = 默认 4x，1 = 关闭
    Context(void* native_window, bool enable_validation, std::uint32_t requested_sample_count);
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

    [[nodiscard]] VkInstance instance() const noexcept;
    [[nodiscard]] VkPhysicalDevice physicalDevice() const noexcept;
    [[nodiscard]] VkDevice device() const noexcept;
    [[nodiscard]] VkSurfaceKHR surface() const noexcept;
    [[nodiscard]] std::uint32_t graphicsFamily() const noexcept;
    [[nodiscard]] std::uint32_t presentFamily() const noexcept;
    [[nodiscard]] VkQueue graphicsQueue() const noexcept;
    [[nodiscard]] VkQueue presentQueue() const noexcept;
    [[nodiscard]] std::uint32_t validationErrorCount() const noexcept;
    // MSAA 采样数（设备与交换链都支持的 2 的幂，1 = 关闭）
    [[nodiscard]] VkSampleCountFlagBits sampleCount() const noexcept {
        return sample_count_;
    }
    [[nodiscard]] bool samplerAnisotropySupported() const noexcept {
        return sampler_anisotropy_supported_;
    }
    [[nodiscard]] float maxSamplerAnisotropy() const noexcept {
        return max_sampler_anisotropy_;
    }
    [[nodiscard]] bool rayTracingSupported() const noexcept {
        return ray_tracing_supported_;
    }
    [[nodiscard]] const RayTracingApi& rayTracing() const noexcept {
        return ray_tracing_api_;
    }

    // 查找满足类型位掩码与属性要求的内存类型；失败抛异常
    [[nodiscard]] std::uint32_t findMemoryType(std::uint32_t type_bits,
                                               VkMemoryPropertyFlags properties) const;

    // GPU 内存记账：统计引擎显式 vkAllocateMemory 的存活字节数。
    // 用于长时回归检测引擎侧分配泄漏；交换链图像由驱动管理、不计入。
    void trackMemoryAllocate(VkDeviceMemory memory, std::uint64_t bytes);
    void trackMemoryFree(VkDeviceMemory memory);
    [[nodiscard]] std::uint64_t allocatedMemoryBytes() const noexcept {
        return allocated_memory_bytes_.load(std::memory_order_relaxed);
    }

private:
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debug_messenger_ = VK_NULL_HANDLE;
    PFN_vkDestroyDebugUtilsMessengerEXT destroy_debug_messenger_ = nullptr;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;

    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_properties_{};
    VkDevice device_ = VK_NULL_HANDLE;
    std::uint32_t graphics_family_ = 0;
    std::uint32_t present_family_ = 0;
    VkQueue graphics_queue_ = VK_NULL_HANDLE;
    VkQueue present_queue_ = VK_NULL_HANDLE;
    VkSampleCountFlagBits sample_count_ = VK_SAMPLE_COUNT_1_BIT;
    bool sampler_anisotropy_supported_ = false;
    float max_sampler_anisotropy_ = 1.0f;
    bool ray_tracing_supported_ = false;
    RayTracingApi ray_tracing_api_{};

    std::atomic<std::uint32_t> validation_errors_{0};
    std::atomic<std::uint64_t> allocated_memory_bytes_{0};
    std::mutex memory_mutex_;
    std::unordered_map<VkDeviceMemory, std::uint64_t> memory_sizes_;
};

// 交换链：帧交换、图像视图、深度附件与重建
class Swapchain {
public:
    static constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;

    // native_window：SDL_Window*（尺寸查询用）
    Swapchain(Context& context, void* native_window);
    ~Swapchain();
    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;
    Swapchain(Swapchain&&) = delete;
    Swapchain& operator=(Swapchain&&) = delete;

    // 帧开始：等待帧槽、获取图像、开启命令录制（含清屏与深度）；false = 本帧跳过
    [[nodiscard]] bool beginFrame(const ClearColor& clear_color);
    void endFrame();
    void waitIdle();

    // 交换链默认 pass：beginFrame 后调用（清屏 + 深度 + 视口）
    void beginPass();
    void endPass();
    [[nodiscard]] bool passActive() const noexcept { return in_pass_; }

    // beginFrame 之后有效：当前录制中的命令缓冲
    [[nodiscard]] VkCommandBuffer commandBuffer() const noexcept;
    [[nodiscard]] VkExtent2D extent() const noexcept;
    [[nodiscard]] VkFormat format() const noexcept;
    // 当前帧槽（0..1）；beginFrame 后指向正在录制的槽
    [[nodiscard]] std::uint32_t frameSlot() const noexcept { return frame_slot_; }
    // 交换链图像数量（供调试 UI 初始化）
    [[nodiscard]] std::uint32_t imageCount() const noexcept {
        return static_cast<std::uint32_t>(images_.size());
    }
    // MSAA 采样数（1 = 关闭）
    [[nodiscard]] VkSampleCountFlagBits sampleCount() const noexcept {
        return sample_count_;
    }

private:
    struct FrameSlot {
        VkCommandPool pool_ = VK_NULL_HANDLE;
        VkCommandBuffer commands_ = VK_NULL_HANDLE;
        VkSemaphore image_available_ = VK_NULL_HANDLE;
        VkFence in_flight_ = VK_NULL_HANDLE;
    };

    void createFrameSlots();
    void destroyFrameSlots();
    void createSwapchainResources();
    void destroySwapchainResources();
    void createDepthResources();
    void destroyDepthResources();
    void createMsaaColorResources();
    void destroyMsaaColorResources();
    void rebuild();

    Context& context_;
    void* window_ = nullptr;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{0, 0};
    VkImage depth_image_ = VK_NULL_HANDLE;
    VkDeviceMemory depth_memory_ = VK_NULL_HANDLE;
    VkImageView depth_view_ = VK_NULL_HANDLE;
    // MSAA 颜色附件（每个交换链图像一个；resolve 到交换链图像）
    VkSampleCountFlagBits sample_count_ = VK_SAMPLE_COUNT_1_BIT;
    std::vector<VkImage> msaa_color_images_;
    std::vector<VkDeviceMemory> msaa_color_memories_;
    std::vector<VkImageView> msaa_color_views_;
    std::vector<VkImage> images_;
    std::vector<VkImageView> image_views_;
    std::vector<VkSemaphore> render_finished_;
    std::array<FrameSlot, 2> frames_{};
    std::uint32_t frame_slot_ = 0;
    std::uint32_t image_index_ = 0;
    bool in_frame_ = false;
    bool in_pass_ = false;
    bool rebuild_pending_ = false;
    ClearColor clear_color_{};
};

} // namespace ow::rhi::vulkan_backend
