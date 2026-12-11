// 输入系统自检：按键/鼠标状态机、帧间语义、边界输入。
// 纯事件驱动测试，不需要窗口或 GPU。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/gfx/window.hpp>
#include <ow/input.hpp>

#include <SDL3/SDL.h>

#include <cstdint>
#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

ow::gfx::WindowEvent makeKeyEvent(ow::gfx::WindowEvent::Type type, SDL_Scancode scancode) {
    ow::gfx::WindowEvent event{};
    event.type_ = type;
    event.key_ = static_cast<std::uint32_t>(scancode);
    return event;
}

ow::gfx::WindowEvent makeMotion(float x, float y, float delta_x, float delta_y) {
    ow::gfx::WindowEvent event{};
    event.type_ = ow::gfx::WindowEvent::Type::MouseMoved;
    event.x_ = x;
    event.y_ = y;
    event.delta_x_ = delta_x;
    event.delta_y_ = delta_y;
    return event;
}

} // namespace

int main() {
    using ow::gfx::WindowEvent;
    using ow::input::Key;
    using ow::input::MouseButton;

    // 1. 按住 / 本帧按下 / 本帧释放语义
    {
        ow::input::Input input;
        input.beginFrame();
        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyDown, SDL_SCANCODE_W));
        check(input.keyDown(Key::W), "按下后 keyDown 为真");
        check(input.keyPressed(Key::W), "按下当帧 keyPressed 为真");
        check(!input.keyDown(Key::A), "未涉及的键保持为假");

        input.beginFrame();
        check(input.keyDown(Key::W), "下一帧仍按住（状态持续）");
        check(!input.keyPressed(Key::W), "keyPressed 仅当帧有效");

        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyUp, SDL_SCANCODE_W));
        check(!input.keyDown(Key::W), "释放后 keyDown 为假");
        check(input.keyReleased(Key::W), "释放当帧 keyReleased 为真");

        input.beginFrame();
        check(!input.keyReleased(Key::W), "keyReleased 仅当帧有效");
    }

    // 2. 同帧快速点按：按下与释放都要被捕获
    {
        ow::input::Input input;
        input.beginFrame();
        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyDown, SDL_SCANCODE_SPACE));
        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyUp, SDL_SCANCODE_SPACE));
        check(input.keyPressed(Key::Space), "快速点按捕获按下");
        check(input.keyReleased(Key::Space), "快速点按捕获释放");
        check(!input.keyDown(Key::Space), "点按结束状态为未按");
    }

    // 3. 修饰键与方向键映射
    {
        ow::input::Input input;
        input.beginFrame();
        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyDown, SDL_SCANCODE_LSHIFT));
        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyDown, SDL_SCANCODE_UP));
        check(input.keyDown(Key::LeftShift), "左 Shift 映射正确");
        check(input.keyDown(Key::Up), "方向键映射正确");
        check(!input.keyDown(Key::RightShift), "未按的修饰键为假");
    }

    // 4. 越界 / 未知输入不崩溃
    {
        ow::input::Input input;
        input.beginFrame();
        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyDown, static_cast<SDL_Scancode>(511)));
        input.processEvent(makeKeyEvent(WindowEvent::Type::KeyDown, SDL_SCANCODE_UNKNOWN));
        check(!input.keyDown(Key::Unknown), "Unknown 查询恒为假");
        check(true, "越界 scancode 不崩溃");
    }

    // 5. 鼠标移动：位置取最新值，位移按帧累计
    {
        ow::input::Input input;
        input.beginFrame();
        input.processEvent(makeMotion(100.0f, 50.0f, 10.0f, -5.0f));
        input.processEvent(makeMotion(100.0f, 50.0f, 10.0f, -5.0f));
        const glm::vec2 position = input.mousePosition();
        check(position.x == 100.0f && position.y == 50.0f, "鼠标位置取最后事件值");
        const glm::vec2 delta = input.mouseDelta();
        check(delta.x == 20.0f && delta.y == -10.0f, "鼠标位移当帧累加");
        input.beginFrame();
        check(input.mouseDelta().x == 0.0f && input.mouseDelta().y == 0.0f, "新帧位移清零");
    }

    // 6. 鼠标按键状态
    {
        ow::input::Input input;
        input.beginFrame();
        WindowEvent down{};
        down.type_ = WindowEvent::Type::MouseButtonDown;
        down.button_ = SDL_BUTTON_LEFT;
        down.x_ = 10.0f;
        down.y_ = 10.0f;
        input.processEvent(down);
        check(input.mouseButtonDown(MouseButton::Left), "左键按下状态为真");
        check(input.mouseButtonPressed(MouseButton::Left), "左键本帧按下为真");
        check(!input.mouseButtonDown(MouseButton::Right), "右键保持为假");

        input.beginFrame();
        WindowEvent up = down;
        up.type_ = WindowEvent::Type::MouseButtonUp;
        input.processEvent(up);
        check(!input.mouseButtonDown(MouseButton::Left), "左键释放后状态为假");
        check(input.mouseButtonReleased(MouseButton::Left), "左键本帧释放为真");
    }

    // 7. 滚轮累计与复位
    {
        ow::input::Input input;
        input.beginFrame();
        WindowEvent wheel{};
        wheel.type_ = WindowEvent::Type::MouseWheel;
        wheel.wheel_y_ = 1.0f;
        input.processEvent(wheel);
        input.processEvent(wheel);
        check(input.wheelDelta() == 2.0f, "滚轮当帧累计");
        input.beginFrame();
        check(input.wheelDelta() == 0.0f, "新帧滚轮清零");
    }

    // 8. 中键 / 右键编号映射
    {
        ow::input::Input input;
        input.beginFrame();
        WindowEvent down{};
        down.type_ = WindowEvent::Type::MouseButtonDown;
        down.button_ = SDL_BUTTON_MIDDLE;
        input.processEvent(down);
        down.button_ = SDL_BUTTON_RIGHT;
        input.processEvent(down);
        check(input.mouseButtonDown(MouseButton::Middle), "中键映射正确");
        check(input.mouseButtonDown(MouseButton::Right), "右键映射正确");
        check(!input.mouseButtonDown(MouseButton::Left), "左键未被误触发");
    }

    // 9. 鼠标按键帧间语义：按住跨帧持续，pressed/released 仅当帧
    {
        ow::input::Input input;
        WindowEvent down{};
        down.type_ = WindowEvent::Type::MouseButtonDown;
        down.button_ = SDL_BUTTON_LEFT;

        input.beginFrame();
        input.processEvent(down);
        check(input.mouseButtonPressed(MouseButton::Left), "按下当帧 pressed");

        input.beginFrame();
        check(input.mouseButtonDown(MouseButton::Left), "按住状态跨帧持续");
        check(!input.mouseButtonPressed(MouseButton::Left), "pressed 仅当帧");

        input.processEvent(down);  // 按住期间重复收到 DOWN（部分平台会发）
        check(input.mouseButtonDown(MouseButton::Left), "重复 DOWN 保持按下");
        check(!input.mouseButtonPressed(MouseButton::Left), "重复 DOWN 不产生 pressed");

        WindowEvent up = down;
        up.type_ = WindowEvent::Type::MouseButtonUp;
        input.processEvent(up);
        check(input.mouseButtonReleased(MouseButton::Left), "释放当帧 released");

        input.beginFrame();
        check(!input.mouseButtonReleased(MouseButton::Left), "released 仅当帧");
        check(!input.mouseButtonDown(MouseButton::Left), "释放后不再按下");
    }

    // 10. 未按下时的 UP 忽略；多键并行互不干扰
    {
        ow::input::Input input;
        input.beginFrame();
        WindowEvent up{};
        up.type_ = WindowEvent::Type::MouseButtonUp;
        up.button_ = SDL_BUTTON_LEFT;
        input.processEvent(up);
        check(!input.mouseButtonReleased(MouseButton::Left), "未按过的 UP 被忽略");

        WindowEvent down = up;
        down.type_ = WindowEvent::Type::MouseButtonDown;
        down.button_ = SDL_BUTTON_LEFT;
        input.processEvent(down);
        down.button_ = SDL_BUTTON_RIGHT;
        input.processEvent(down);
        check(input.mouseButtonDown(MouseButton::Left) && input.mouseButtonDown(MouseButton::Right),
              "左右键可同时按住");

        input.processEvent(up);  // 释放左键
        check(!input.mouseButtonDown(MouseButton::Left), "左键已释放");
        check(input.mouseButtonDown(MouseButton::Right), "释放左键不影响右键");
    }

    // 11. 越界按钮编号：忽略且不崩溃
    {
        ow::input::Input input;
        input.beginFrame();
        WindowEvent down{};
        down.type_ = WindowEvent::Type::MouseButtonDown;
        down.button_ = 0;
        input.processEvent(down);
        down.button_ = 200;
        input.processEvent(down);
        check(!input.mouseButtonDown(MouseButton::Left) && !input.mouseButtonDown(MouseButton::Right),
              "越界按钮不改变任何状态");
    }

    // 12. 按键事件附带坐标：同步更新鼠标位置
    {
        ow::input::Input input;
        input.beginFrame();
        input.processEvent(makeMotion(10.0f, 20.0f, 0.0f, 0.0f));
        WindowEvent down{};
        down.type_ = WindowEvent::Type::MouseButtonDown;
        down.button_ = SDL_BUTTON_LEFT;
        down.x_ = 300.0f;
        down.y_ = 200.0f;
        input.processEvent(down);
        const glm::vec2 position = input.mousePosition();
        check(position.x == 300.0f && position.y == 200.0f, "按键事件附带的位置更新鼠标位置");
    }

    // 13. 相对模式拖拽：正负位移混合累计
    {
        ow::input::Input input;
        input.beginFrame();
        input.processEvent(makeMotion(0.0f, 0.0f, 12.5f, -3.0f));
        input.processEvent(makeMotion(0.0f, 0.0f, -2.5f, 8.0f));
        input.processEvent(makeMotion(0.0f, 0.0f, 5.0f, 0.0f));
        const glm::vec2 delta = input.mouseDelta();
        check(delta.x == 15.0f && delta.y == 5.0f, "拖拽位移按帧精确累计");
    }

    // 14. 滚轮双向：水平累计 + 垂直负值（向下为负）
    {
        ow::input::Input input;
        input.beginFrame();
        WindowEvent wheel{};
        wheel.type_ = WindowEvent::Type::MouseWheel;
        wheel.wheel_x_ = 2.0f;
        wheel.wheel_y_ = -1.0f;
        input.processEvent(wheel);
        check(input.wheelDeltaX() == 2.0f, "水平滚轮累计");
        check(input.wheelDelta() == -1.0f, "垂直滚轮支持负值（向下滚动）");
        input.beginFrame();
        check(input.wheelDeltaX() == 0.0f, "新帧水平滚轮清零");
    }

    // 15. 输入法：预编辑持续状态 + 提交文本按帧清空
    {
        ow::input::Input input;
        input.beginFrame();
        WindowEvent editing{};
        editing.type_ = WindowEvent::Type::TextEditing;
        editing.text_ = "ni";
        editing.edit_start_ = 2;
        editing.edit_length_ = 0;
        input.processEvent(editing);
        check(input.textEditing() == "ni", "预编辑文本记录");
        check(input.editingStart() == 2 && input.editingLength() == 0,
              "预编辑光标位置");
        check(input.textInput().empty(), "预编辑阶段没有提交文本");

        WindowEvent commit{};
        commit.type_ = WindowEvent::Type::TextInput;
        commit.text_ = "你";
        input.processEvent(commit);
        check(input.textInput() == "你", "提交文本（UTF-8）");

        // 预编辑结束：空串，但提交内容仍在同一帧内
        editing.text_.clear();
        input.processEvent(editing);
        check(input.textEditing().empty(), "空预编辑表示结束");
        check(input.textInput() == "你", "预编辑结束不清除本帧提交");

        input.beginFrame();
        check(input.textInput().empty(), "新帧清空提交文本");
        check(input.textEditing().empty(), "新帧保留预编辑状态语义（已结束）");

        // 多段提交按帧拼接
        commit.text_ = "a";
        input.processEvent(commit);
        commit.text_ = "b";
        input.processEvent(commit);
        check(input.textInput() == "ab", "同帧多次提交拼接");
    }

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 输入系统自检全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
