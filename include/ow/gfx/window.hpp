// SDL3 窗口：创建、事件轮询、像素尺寸与原生句柄。
// 职责：窗口生命周期、逐条事件轮询（简化后的平台无关事件）、原生句柄暴露（渲染后端用）。
// 约束：
//   - 必须晚于 Platform 创建、早于 Platform 销毁；
//   - 表面/交换链由渲染后端管理（见 ow::rhi），窗口只提供原生句柄。
// 线程安全：窗口与事件操作限主线程；像素尺寸查询可跨线程。

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

struct SDL_Window;  // 前置声明：公共头不引入 SDL 头

namespace ow::gfx {

// 简化窗口事件（平台无关）。
struct WindowEvent {
    enum class Type {
        QuitRequested,    // 关闭请求（窗口按钮 / SDL 退出事件）
        Resized,          // 窗口尺寸变化（像素尺寸可能随之变化）
        KeyDown,          // 键盘按下（含自动重复；repeat 由事件层过滤）
        KeyUp,            // 键盘释放
        MouseMoved,       // 鼠标移动
        MouseButtonDown,  // 鼠标按键按下
        MouseButtonUp,    // 鼠标按键释放
        MouseWheel,       // 滚轮滚动
        TextInput,        // 输入法/键盘提交的 UTF-8 文本（需先 setTextInputEnabled）
        TextEditing,      // 输入法预编辑文本变化（空串表示结束）
    };

    Type type_;
    std::uint32_t key_ = 0;    // 键盘事件：SDL scancode（物理键位）
    std::uint8_t button_ = 0;  // 鼠标键事件：SDL 按钮值（1=左 2=中 3=右）
    float x_ = 0.0f;           // 鼠标：窗口内坐标（逻辑像素）
    float y_ = 0.0f;
    float delta_x_ = 0.0f;     // 鼠标：相对位移
    float delta_y_ = 0.0f;
    float wheel_x_ = 0.0f;     // 滚轮：水平增量
    float wheel_y_ = 0.0f;     // 滚轮：垂直增量（向上为正）
    std::string text_;         // 文本事件：UTF-8
    int edit_start_ = 0;       // 预编辑光标起点（字节偏移）
    int edit_length_ = 0;      // 预编辑选中长度
};

class Window {
public:
    Window(std::string_view title, int width, int height);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&&) = delete;
    Window& operator=(Window&&) = delete;

    // 逐条消费待处理事件；返回 false 表示事件队列已空
    [[nodiscard]] bool pollEvent(WindowEvent& event) noexcept;

    [[nodiscard]] bool closeRequested() const noexcept;
    void requestClose() noexcept;

    // 绘制用像素尺寸（高 DPI 下与逻辑尺寸不同）；最小化时可能为 0
    [[nodiscard]] int pixelWidth() const noexcept;
    [[nodiscard]] int pixelHeight() const noexcept;
    // 逻辑尺寸（鼠标坐标使用）；最小化时可能为 0
    [[nodiscard]] int logicalWidth() const noexcept;
    [[nodiscard]] int logicalHeight() const noexcept;

    // 相对鼠标模式（FPS 视角/拖拽捕捉）：隐藏光标，位移改为相对增量
    void setRelativeMouseMode(bool enabled) noexcept;
    [[nodiscard]] bool relativeMouseMode() const noexcept;

    // 文本输入：开启后收到 TextInput/TextEditing 事件（SDL 默认不接收）。
    // 开启会激活系统输入法，部分平台可能吞掉按键事件；只在需要输入时开启。
    void setTextInputEnabled(bool enabled) noexcept;
    [[nodiscard]] bool textInputEnabled() const noexcept { return text_input_enabled_; }

    // 文本输入区域（窗口逻辑坐标，原点左上）：系统输入法候选窗会靠近该区域，
    // 不遮挡正在输入的文本；宽或高 <= 0 清除。应用把输入控件/WebView 光标
    // 位置映射成窗口矩形后调用，候选窗即可跟随页面内控件。
    void setTextInputArea(int x, int y, int width, int height, int cursor = 0) noexcept;

    // 原生窗口句柄（当前为 SDL_Window*；供渲染后端创建表面与交换链）。
    // 窗口必须晚于渲染后端创建、早于其销毁。
    [[nodiscard]] void* nativeHandle() const noexcept;

    // 原始事件接收器（调试 UI 用）：每条 SDL 事件在 pollEvent 内同步回调。
    // native_event 指向 SDL_Event，仅回调期间有效；上层不得保存。
    // 契约：接收器必须在本窗口销毁前移除（传空 function 清除）。
    using EventSink = std::function<void(const void* native_event)>;
    void setEventSink(EventSink sink);

private:
    SDL_Window* handle_ = nullptr;
    bool close_requested_ = false;
    bool text_input_enabled_ = false;
    EventSink event_sink_;
};

} // namespace ow::gfx
