// 键盘鼠标输入系统。
// 职责：把窗口事件流整理成"每帧状态"——按键按住/本帧按下/本帧释放、
//       鼠标位置/位移、鼠标按键、滚轮、系统输入法文本（预编辑/提交）。
// 设计：纯状态机——不探测、不轮询，事件全部由 Window 提供，
//       不依赖窗口/GPU，可直接单元测试（见 tests/test_input.cpp）。
// 用法（主循环内，每帧先 beginFrame 再喂事件，然后查询）：
//   input.beginFrame();
//   ow::gfx::WindowEvent event;
//   while (window.pollEvent(event)) input.processEvent(event);
//   if (input.keyPressed(Key::Escape)) window.requestClose();
// 线程安全：无。主线程使用。

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include <glm/glm.hpp>

namespace ow::gfx {
struct WindowEvent;
}

namespace ow::input {

// 键盘键位（引擎抽象：物理位置语义，与键盘布局无关）
enum class Key : std::uint8_t {
    Unknown = 0,

    // 字母
    A,
    B,
    C,
    D,
    E,
    F,
    G,
    H,
    I,
    J,
    K,
    L,
    M,
    N,
    O,
    P,
    Q,
    R,
    S,
    T,
    U,
    V,
    W,
    X,
    Y,
    Z,

    // 主键盘数字
    Num0,
    Num1,
    Num2,
    Num3,
    Num4,
    Num5,
    Num6,
    Num7,
    Num8,
    Num9,

    // 编辑与控制
    Escape,
    Enter,
    Tab,
    Backspace,
    Space,
    Insert,
    Delete,
    Home,
    End,
    PageUp,
    PageDown,

    // 方向键
    Up,
    Down,
    Left,
    Right,

    // 修饰键
    LeftShift,
    RightShift,
    LeftCtrl,
    RightCtrl,
    LeftAlt,
    RightAlt,
    LeftSuper,
    RightSuper,

    // 功能键
    F1,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    F10,
    F11,
    F12,
};

// 鼠标按键
enum class MouseButton : std::uint8_t { Left, Middle, Right };

class Input {
public:
    Input() = default;

    // 开新帧：清零"本帧按下/释放"与鼠标位移/滚轮；按住状态保留。
    // 每帧在所有事件处理之前调用一次。
    void beginFrame() noexcept;

    // 消费一条窗口事件（来自 Window::pollEvent）
    void processEvent(const ow::gfx::WindowEvent& event) noexcept;

    // 键盘：是否按住
    [[nodiscard]] bool keyDown(Key key) const noexcept;
    // 键盘：本帧刚按下
    [[nodiscard]] bool keyPressed(Key key) const noexcept;
    // 键盘：本帧刚释放
    [[nodiscard]] bool keyReleased(Key key) const noexcept;

    [[nodiscard]] bool mouseButtonDown(MouseButton button) const noexcept;
    [[nodiscard]] bool mouseButtonPressed(MouseButton button) const noexcept;
    [[nodiscard]] bool mouseButtonReleased(MouseButton button) const noexcept;

    // 鼠标：窗口内坐标（逻辑像素，最后一条鼠标事件的值）
    [[nodiscard]] glm::vec2 mousePosition() const noexcept;
    // 鼠标：本帧累计相对位移（相对模式下即原始运动量）
    [[nodiscard]] glm::vec2 mouseDelta() const noexcept;
    // 滚轮：本帧累计垂直增量（向上为正）
    [[nodiscard]] float wheelDelta() const noexcept;
    // 滚轮：本帧累计水平增量（向右为正）
    [[nodiscard]] float wheelDeltaX() const noexcept;

    // 文本输入（需先 Window::setTextInputEnabled(true)）：
    // 本帧提交的 UTF-8 文本，beginFrame 清空
    [[nodiscard]] const std::string& textInput() const noexcept { return text_input_; }
    // 当前输入法预编辑文本（空串表示没有预编辑）；持续状态，不随帧清空
    [[nodiscard]] const std::string& textEditing() const noexcept {
        return text_editing_;
    }
    // 预编辑光标起点与选中长度（UTF-8 字节偏移）
    [[nodiscard]] int editingStart() const noexcept { return editing_start_; }
    [[nodiscard]] int editingLength() const noexcept { return editing_length_; }

private:
    // SDL3 scancode 空间上限（cpp 内 static_assert 与 SDL_SCANCODE_COUNT 对齐）
    static constexpr std::size_t MAX_SCANCODE = 512;
    // SDL 鼠标按钮编号空间（1=左 2=中 3=右，其余少用）
    static constexpr std::size_t MAX_MOUSE_BUTTON = 8;

    std::array<bool, MAX_SCANCODE> keys_down_{};
    std::array<bool, MAX_SCANCODE> keys_pressed_{};
    std::array<bool, MAX_SCANCODE> keys_released_{};

    std::array<bool, MAX_MOUSE_BUTTON> buttons_down_{};
    std::array<bool, MAX_MOUSE_BUTTON> buttons_pressed_{};
    std::array<bool, MAX_MOUSE_BUTTON> buttons_released_{};

    glm::vec2 mouse_position_{0.0f};
    glm::vec2 mouse_delta_{0.0f};
    float wheel_delta_ = 0.0f;
    float wheel_delta_x_ = 0.0f;
    std::string text_input_;
    std::string text_editing_;
    int editing_start_ = 0;
    int editing_length_ = 0;
};

} // namespace ow::input
