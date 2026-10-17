// 平台层：SDL 子系统的生命周期与平台能力查询。
// 职责：持有 SDL 视频子系统（引用计数式初始化），供窗口/输入/将来的音频等使用；
//       提供创建 Vulkan 实例所需的平台扩展列表。
// 约束：任何图形相关对象（窗口、Vulkan 实例等）必须晚于本对象创建、早于本对象销毁。

#pragma once

#include <vector>

namespace ow::gfx {

class Platform {
public:
    Platform();
    ~Platform();
    Platform(const Platform&) = delete;
    Platform& operator=(const Platform&) = delete;
    Platform(Platform&&) = delete;
    Platform& operator=(Platform&&) = delete;

    // 当前视频驱动要求的 Vulkan 实例扩展（如 wayland/X11 表面扩展）。
    // 在 SDL 视频子系统就绪后随时可调用。
    [[nodiscard]] std::vector<const char*> vulkanInstanceExtensions() const;
};

} // namespace ow::gfx
