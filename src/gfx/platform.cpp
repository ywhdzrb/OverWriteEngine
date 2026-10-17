// 平台层实现：SDL 子系统的进出与扩展查询。

#include "ow/gfx/platform.hpp"

#include <format>
#include <stdexcept>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "ow/log.hpp"

namespace ow::gfx {

Platform::Platform() {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        throw std::runtime_error(std::format("SDL 视频子系统初始化失败：{}", SDL_GetError()));
    }
    const char* driver = SDL_GetCurrentVideoDriver();
    OW_LOG_INFO("平台层就绪：SDL3 {}（视频驱动 {}）", SDL_GetVersion(), driver != nullptr ? driver : "未知");
}

Platform::~Platform() {
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

std::vector<const char*> Platform::vulkanInstanceExtensions() const {
    Uint32 count = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    if (names == nullptr) {
        throw std::runtime_error(std::format("查询 Vulkan 平台扩展失败：{}", SDL_GetError()));
    }
    return std::vector<const char*>(names, names + count);
}

} // namespace ow::gfx
