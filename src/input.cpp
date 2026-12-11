// 键盘鼠标输入系统实现：事件到每帧状态的转换与查询。

#include "ow/input.hpp"

#include <cstddef>

#include <SDL3/SDL.h>

#include "ow/gfx/window.hpp"

namespace ow::input {
namespace {

// 与 SDL scancode 空间保持同步（scancode 是 USB HID 表，上限远小于 512）
static_assert(SDL_SCANCODE_COUNT <= 512, "Input::MAX_SCANCODE 需要覆盖 SDL3 的 scancode 空间");

// Key → SDL scancode 映射（未知键返回 SDL_SCANCODE_UNKNOWN）
constexpr SDL_Scancode toScancode(Key key) noexcept {
    switch (key) {
        case Key::A:
            return SDL_SCANCODE_A;
        case Key::B:
            return SDL_SCANCODE_B;
        case Key::C:
            return SDL_SCANCODE_C;
        case Key::D:
            return SDL_SCANCODE_D;
        case Key::E:
            return SDL_SCANCODE_E;
        case Key::F:
            return SDL_SCANCODE_F;
        case Key::G:
            return SDL_SCANCODE_G;
        case Key::H:
            return SDL_SCANCODE_H;
        case Key::I:
            return SDL_SCANCODE_I;
        case Key::J:
            return SDL_SCANCODE_J;
        case Key::K:
            return SDL_SCANCODE_K;
        case Key::L:
            return SDL_SCANCODE_L;
        case Key::M:
            return SDL_SCANCODE_M;
        case Key::N:
            return SDL_SCANCODE_N;
        case Key::O:
            return SDL_SCANCODE_O;
        case Key::P:
            return SDL_SCANCODE_P;
        case Key::Q:
            return SDL_SCANCODE_Q;
        case Key::R:
            return SDL_SCANCODE_R;
        case Key::S:
            return SDL_SCANCODE_S;
        case Key::T:
            return SDL_SCANCODE_T;
        case Key::U:
            return SDL_SCANCODE_U;
        case Key::V:
            return SDL_SCANCODE_V;
        case Key::W:
            return SDL_SCANCODE_W;
        case Key::X:
            return SDL_SCANCODE_X;
        case Key::Y:
            return SDL_SCANCODE_Y;
        case Key::Z:
            return SDL_SCANCODE_Z;
        case Key::Num0:
            return SDL_SCANCODE_0;
        case Key::Num1:
            return SDL_SCANCODE_1;
        case Key::Num2:
            return SDL_SCANCODE_2;
        case Key::Num3:
            return SDL_SCANCODE_3;
        case Key::Num4:
            return SDL_SCANCODE_4;
        case Key::Num5:
            return SDL_SCANCODE_5;
        case Key::Num6:
            return SDL_SCANCODE_6;
        case Key::Num7:
            return SDL_SCANCODE_7;
        case Key::Num8:
            return SDL_SCANCODE_8;
        case Key::Num9:
            return SDL_SCANCODE_9;
        case Key::Escape:
            return SDL_SCANCODE_ESCAPE;
        case Key::Enter:
            return SDL_SCANCODE_RETURN;
        case Key::Tab:
            return SDL_SCANCODE_TAB;
        case Key::Backspace:
            return SDL_SCANCODE_BACKSPACE;
        case Key::Space:
            return SDL_SCANCODE_SPACE;
        case Key::Insert:
            return SDL_SCANCODE_INSERT;
        case Key::Delete:
            return SDL_SCANCODE_DELETE;
        case Key::Home:
            return SDL_SCANCODE_HOME;
        case Key::End:
            return SDL_SCANCODE_END;
        case Key::PageUp:
            return SDL_SCANCODE_PAGEUP;
        case Key::PageDown:
            return SDL_SCANCODE_PAGEDOWN;
        case Key::Up:
            return SDL_SCANCODE_UP;
        case Key::Down:
            return SDL_SCANCODE_DOWN;
        case Key::Left:
            return SDL_SCANCODE_LEFT;
        case Key::Right:
            return SDL_SCANCODE_RIGHT;
        case Key::LeftShift:
            return SDL_SCANCODE_LSHIFT;
        case Key::RightShift:
            return SDL_SCANCODE_RSHIFT;
        case Key::LeftCtrl:
            return SDL_SCANCODE_LCTRL;
        case Key::RightCtrl:
            return SDL_SCANCODE_RCTRL;
        case Key::LeftAlt:
            return SDL_SCANCODE_LALT;
        case Key::RightAlt:
            return SDL_SCANCODE_RALT;
        case Key::LeftSuper:
            return SDL_SCANCODE_LGUI;
        case Key::RightSuper:
            return SDL_SCANCODE_RGUI;
        case Key::F1:
            return SDL_SCANCODE_F1;
        case Key::F2:
            return SDL_SCANCODE_F2;
        case Key::F3:
            return SDL_SCANCODE_F3;
        case Key::F4:
            return SDL_SCANCODE_F4;
        case Key::F5:
            return SDL_SCANCODE_F5;
        case Key::F6:
            return SDL_SCANCODE_F6;
        case Key::F7:
            return SDL_SCANCODE_F7;
        case Key::F8:
            return SDL_SCANCODE_F8;
        case Key::F9:
            return SDL_SCANCODE_F9;
        case Key::F10:
            return SDL_SCANCODE_F10;
        case Key::F11:
            return SDL_SCANCODE_F11;
        case Key::F12:
            return SDL_SCANCODE_F12;
        case Key::Unknown:
            break;
    }
    return SDL_SCANCODE_UNKNOWN;
}

// 鼠标按钮枚举 → 内部状态数组下标（SDL 按钮值 - 1）
std::size_t buttonIndex(MouseButton button) noexcept {
    return static_cast<std::size_t>(button);
}

} // namespace

void Input::beginFrame() noexcept {
    keys_pressed_.fill(false);
    keys_released_.fill(false);
    buttons_pressed_.fill(false);
    buttons_released_.fill(false);
    mouse_delta_ = glm::vec2{0.0f};
    wheel_delta_ = 0.0f;
    wheel_delta_x_ = 0.0f;
    text_input_.clear();
}

void Input::processEvent(const ow::gfx::WindowEvent& event) noexcept {
    using EventType = ow::gfx::WindowEvent::Type;

    switch (event.type_) {
        case EventType::KeyDown: {
            const std::size_t scancode = event.key_;
            if (scancode < MAX_SCANCODE && !keys_down_[scancode]) {
                keys_down_[scancode] = true;
                keys_pressed_[scancode] = true;
            }
            break;
        }
        case EventType::KeyUp: {
            const std::size_t scancode = event.key_;
            if (scancode < MAX_SCANCODE && keys_down_[scancode]) {
                keys_down_[scancode] = false;
                keys_released_[scancode] = true;
            }
            break;
        }
        case EventType::MouseMoved:
            mouse_position_ = {event.x_, event.y_};
            mouse_delta_ += glm::vec2{event.delta_x_, event.delta_y_};
            break;
        case EventType::MouseButtonDown: {
            if (event.button_ == 0 || event.button_ > MAX_MOUSE_BUTTON) {
                break;  // 未知按钮编号：忽略
            }
            const std::size_t index = event.button_ - 1;
            mouse_position_ = {event.x_, event.y_};
            if (!buttons_down_[index]) {
                buttons_down_[index] = true;
                buttons_pressed_[index] = true;
            }
            break;
        }
        case EventType::MouseButtonUp: {
            if (event.button_ == 0 || event.button_ > MAX_MOUSE_BUTTON) {
                break;
            }
            const std::size_t index = event.button_ - 1;
            mouse_position_ = {event.x_, event.y_};
            if (buttons_down_[index]) {
                buttons_down_[index] = false;
                buttons_released_[index] = true;
            }
            break;
        }
        case EventType::MouseWheel:
            wheel_delta_ += event.wheel_y_;
            wheel_delta_x_ += event.wheel_x_;
            break;
        case EventType::TextInput:
            // 分配失败时丢弃文本输入（避免在 noexcept 路径上终止进程）
            try {
                text_input_ += event.text_;
            } catch (...) {
            }
            break;
        case EventType::TextEditing:
            try {
                text_editing_ = event.text_;
            } catch (...) {
            }
            editing_start_ = event.edit_start_;
            editing_length_ = event.edit_length_;
            break;
        case EventType::QuitRequested:
        case EventType::Resized:
            break;  // 与输入状态无关
    }
}

bool Input::keyDown(Key key) const noexcept {
    const SDL_Scancode scancode = toScancode(key);
    return scancode != SDL_SCANCODE_UNKNOWN && keys_down_[static_cast<std::size_t>(scancode)];
}

bool Input::keyPressed(Key key) const noexcept {
    const SDL_Scancode scancode = toScancode(key);
    return scancode != SDL_SCANCODE_UNKNOWN && keys_pressed_[static_cast<std::size_t>(scancode)];
}

bool Input::keyReleased(Key key) const noexcept {
    const SDL_Scancode scancode = toScancode(key);
    return scancode != SDL_SCANCODE_UNKNOWN && keys_released_[static_cast<std::size_t>(scancode)];
}

bool Input::mouseButtonDown(MouseButton button) const noexcept {
    return buttons_down_[buttonIndex(button)];
}

bool Input::mouseButtonPressed(MouseButton button) const noexcept {
    return buttons_pressed_[buttonIndex(button)];
}

bool Input::mouseButtonReleased(MouseButton button) const noexcept {
    return buttons_released_[buttonIndex(button)];
}

glm::vec2 Input::mousePosition() const noexcept {
    return mouse_position_;
}

glm::vec2 Input::mouseDelta() const noexcept {
    return mouse_delta_;
}

float Input::wheelDelta() const noexcept {
    return wheel_delta_;
}

float Input::wheelDeltaX() const noexcept {
    return wheel_delta_x_;
}

} // namespace ow::input
