// Vulkan 后端工厂。
// 约束：设备必须晚于 Platform/Window 创建、早于两者销毁（surface 依赖窗口）。

#pragma once

#include <memory>

#include "ow/rhi/rhi.hpp"

namespace ow::rhi {

struct VulkanDeviceDesc {
    // 原生窗口句柄（当前约定：SDL_Window*；后端内部据此创建 VkSurfaceKHR）
    void* native_window_ = nullptr;
    bool enable_validation_ = true;
    // MSAA 采样数：0 = 默认 4x，1 = 关闭，其余按 2 的幂向下取整并检查设备支持
    std::uint32_t sample_count_ = 4;
};

// 创建 Vulkan 后端设备；失败抛 std::runtime_error
[[nodiscard]] std::unique_ptr<Device> createVulkanDevice(const VulkanDeviceDesc& desc);

} // namespace ow::rhi
