// SDL3 窗口实现。

#include "ow/gfx/window.hpp"

#include <cstdlib>
#include <format>
#include <stdexcept>
#include <string>
#include <utility>

#include <SDL3/SDL.h>

#include "ow/log.hpp"

namespace ow::gfx {

namespace {

// 测试/无干扰模式：环境变量 OW_HIDDEN 非空时创建隐藏窗口（ctest 统一设置）
bool hiddenWindowRequested() noexcept {
    const char* value = std::getenv("OW_HIDDEN");
    return value != nullptr && value[0] != '\0';
}

} // namespace

Window::Window(std::string_view title, int width, int height) {
    const std::string owned_title(title);
    const SDL_WindowFlags hidden_flag = hiddenWindowRequested() ? SDL_WINDOW_HIDDEN : 0;
    handle_ = SDL_CreateWindow(owned_title.c_str(), width, height,
                               SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE |
                                   SDL_WINDOW_HIGH_PIXEL_DENSITY | hidden_flag);
    if (handle_ == nullptr) {
        throw std::runtime_error(std::format("窗口创建失败：{}", SDL_GetError()));
    }
    OW_LOG_INFO("窗口已创建：{}（逻辑 {}x{}，像素 {}x{}）", owned_title, width, height, pixelWidth(),
                pixelHeight());
}

Window::~Window() {
    if (handle_ != nullptr) {
        SDL_DestroyWindow(handle_);
    }
}

bool Window::pollEvent(WindowEvent& event) noexcept {
    SDL_Event raw;
    while (SDL_PollEvent(&raw)) {
        // 调试 UI 先看原始事件（文本输入等未映射事件也只在这里可见）
        if (event_sink_) {
            event_sink_(&raw);
        }
        switch (raw.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                close_requested_ = true;
                event = {.type_ = WindowEvent::Type::QuitRequested};
                return true;
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                event = {.type_ = WindowEvent::Type::Resized};
                return true;
            case SDL_EVENT_KEY_DOWN:
                if (!raw.key.repeat) {
                    event = {.type_ = WindowEvent::Type::KeyDown,
                             .key_ = static_cast<std::uint32_t>(raw.key.scancode)};
                    return true;
                }
                break;
            case SDL_EVENT_KEY_UP:
                event = {.type_ = WindowEvent::Type::KeyUp,
                         .key_ = static_cast<std::uint32_t>(raw.key.scancode)};
                return true;
            case SDL_EVENT_MOUSE_MOTION:
                event = {.type_ = WindowEvent::Type::MouseMoved,
                         .x_ = raw.motion.x,
                         .y_ = raw.motion.y,
                         .delta_x_ = raw.motion.xrel,
                         .delta_y_ = raw.motion.yrel};
                return true;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                event = {.type_ = WindowEvent::Type::MouseButtonDown,
                         .button_ = raw.button.button,
                         .x_ = raw.button.x,
                         .y_ = raw.button.y};
                return true;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                event = {.type_ = WindowEvent::Type::MouseButtonUp,
                         .button_ = raw.button.button,
                         .x_ = raw.button.x,
                         .y_ = raw.button.y};
                return true;
            case SDL_EVENT_MOUSE_WHEEL:
                event = {.type_ = WindowEvent::Type::MouseWheel,
                         .wheel_x_ = raw.wheel.x,
                         .wheel_y_ = raw.wheel.y};
                return true;
            case SDL_EVENT_TEXT_INPUT:
                event = {.type_ = WindowEvent::Type::TextInput,
                         .text_ = raw.text.text != nullptr ? raw.text.text : ""};
                return true;
            case SDL_EVENT_TEXT_EDITING:
                event = {.type_ = WindowEvent::Type::TextEditing,
                         .text_ = raw.edit.text != nullptr ? raw.edit.text : "",
                         .edit_start_ = raw.edit.start,
                         .edit_length_ = raw.edit.length};
                return true;
            default:
                break;
        }
    }
    return false;
}

bool Window::closeRequested() const noexcept {
    return close_requested_;
}

void Window::requestClose() noexcept {
    close_requested_ = true;
}

int Window::logicalWidth() const noexcept {
    int width = 0;
    int height = 0;
    if (!SDL_GetWindowSize(handle_, &width, &height)) {
        return 0;
    }
    return width;
}

int Window::logicalHeight() const noexcept {
    int width = 0;
    int height = 0;
    if (!SDL_GetWindowSize(handle_, &width, &height)) {
        return 0;
    }
    return height;
}

int Window::pixelWidth() const noexcept {
    int width = 0;
    int height = 0;
    if (!SDL_GetWindowSizeInPixels(handle_, &width, &height)) {
        return 0;
    }
    return width;
}

int Window::pixelHeight() const noexcept {
    int width = 0;
    int height = 0;
    if (!SDL_GetWindowSizeInPixels(handle_, &width, &height)) {
        return 0;
    }
    return height;
}

void Window::setRelativeMouseMode(bool enabled) noexcept {
    SDL_SetWindowRelativeMouseMode(handle_, enabled);
}

void Window::setTextInputEnabled(bool enabled) noexcept {
    if (enabled == text_input_enabled_) {
        return;
    }
    if (enabled) {
        if (SDL_StartTextInput(handle_)) {
            text_input_enabled_ = true;
        }
    } else {
        SDL_StopTextInput(handle_);
        text_input_enabled_ = false;
    }
}

void Window::setTextInputArea(int x, int y, int width, int height, int cursor) noexcept {
    if (width <= 0 || height <= 0) {
        SDL_SetTextInputArea(handle_, nullptr, 0);
        return;
    }
    const SDL_Rect rect{x, y, width, height};
    SDL_SetTextInputArea(handle_, &rect, cursor);
}

bool Window::relativeMouseMode() const noexcept {
    return SDL_GetWindowRelativeMouseMode(handle_);
}

void* Window::nativeHandle() const noexcept {
    return handle_;
}

void Window::setEventSink(EventSink sink) {
    event_sink_ = std::move(sink);
}

} // namespace ow::gfx
