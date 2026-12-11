// 2D 字体与 UI 测试：UTF-8 解码、字体烘焙/测量、文本渲染像素、
// 控件树布局/命中、按钮点击与滑杆拖动。
// 字体默认用系统 Noto Sans CJK；可用 OW_TEST_FONT 指定其他字体路径。
// 无显示环境时跳过 GPU 部分。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/font.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/sprite_batch.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/ui/ui.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

std::string testFontPath() {
    if (const char* override_path = std::getenv("OW_TEST_FONT");
        override_path != nullptr && *override_path != '\0') {
        return override_path;
    }
    const std::vector<std::string> candidates = {
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    for (const std::string& candidate : candidates) {
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
    }
    return {};
}

int nonBackgroundPixels(const std::vector<std::byte>& pixels) {
    int count = 0;
    for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
        if (pixels[i] != std::byte{0} || pixels[i + 1] != std::byte{0} ||
            pixels[i + 2] != std::byte{0}) {
            ++count;
        }
    }
    return count;
}

} // namespace

int main() {
    using namespace ow;

    // 纯 CPU：UTF-8 解码
    {
        std::size_t offset = 0;
        char32_t codepoint = 0;
        check(gfx::decodeUtf8("A", offset, codepoint) && codepoint == U'A',
              "UTF-8 单字节");
        offset = 0;
        check(gfx::decodeUtf8("\xE4\xBD\xA0", offset, codepoint) && codepoint == 0x4F60,
              "UTF-8 三字节（你）");
        offset = 0;
        check(gfx::decodeUtf8("\xF0\x9F\x98\x80", offset, codepoint) && codepoint == 0x1F600,
              "UTF-8 四字节（emoji）");
        offset = 0;
        check(gfx::decodeUtf8("\xFF", offset, codepoint) && codepoint == 0xFFFD,
              "UTF-8 非法字节替换");
        offset = 0;
        check(!gfx::decodeUtf8("", offset, codepoint), "UTF-8 空串结束");
    }

    const std::string font_path = testFontPath();
    if (font_path.empty()) {
        std::printf("[SKIP] 未找到可用字体，跳过字体与文本渲染测试\n");
        return g_failures == 0 ? 0 : 1;
    }
    std::printf("字体：%s\n", font_path.c_str());

    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过字体与文本渲染测试\n");
        return g_failures == 0 ? 0 : 1;
    }

    try {
        gfx::Platform platform;
        gfx::Window window("OW 字体与 UI 测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });

        // 文本输入开关：开启后系统输入法事件才会进入 WindowEvent 流
        window.setTextInputEnabled(true);
        check(window.textInputEnabled(), "窗口文本输入开启");
        // 输入区域：系统输入法候选窗定位；负数/零尺寸清除
        window.setTextInputArea(16, 32, 200, 24, 4);
        window.setTextInputArea(0, 0, 0, 0);
        check(true, "文本输入区域设置不崩溃");
        window.setTextInputEnabled(false);
        check(!window.textInputEnabled(), "窗口文本输入关闭");

        gfx::Font font(*device, font_path, 24.0f, 512);
        check(font.glyphCount() >= 95, "字体烘焙 ASCII 字形");
        check(font.glyph(U'A') != nullptr && font.glyph(U' ') != nullptr, "查询字形");
        check(font.ascent() > 0.0f && font.lineHeight() > font.ascent(), "字体行度量");
        const glm::vec2 measured = font.measure("Hello");
        check(measured.x > 0.0f && std::abs(measured.y - font.lineHeight()) < 0.01f,
              "measure 单行宽度与行高");
        const glm::vec2 two_lines = font.measure("Hello\nWorld");
        check(std::abs(two_lines.y - font.lineHeight() * 2.0f) < 0.01f,
              "measure 换行累加高度");
        const glm::vec2 wrapped = font.measure("Hello World Hello World", 60.0f);
        check(wrapped.y > font.lineHeight(), "measure 自动换行");

        constexpr std::uint32_t kSize = 64;
        rhi::RenderTargetDesc target_desc{};
        target_desc.size_ = {kSize, kSize};
        target_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::RenderTarget> target =
            device->createRenderTarget(target_desc);

        gfx::SpriteBatch batch(*device, OW_SHADER_DIR, 256,
                               rhi::RenderTargetFormat::Rgba8Unorm, 1);
        gfx::Camera camera;
        camera.setOrthographic(64.0f, 1.0f);

        auto render_text = [&](std::string_view text, const glm::vec2& position) {
            const std::shared_ptr<gfx::Texture> white =
                gfx::Texture::createSolid(*device, glm::vec4(1.0f), false);
            rhi::RenderTarget* targets[] = {target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                 .alpha_ = 1.0f};
            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            commands.beginPass(pass);
            batch.begin(commands, camera, *white);
            const glm::vec2 extent =
                gfx::drawText(batch, font, text, position, glm::vec4(1.0f));
            batch.end();
            commands.endPass();
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> pixels;
            device->readTexture(*target, pixels);
            return std::pair(extent, pixels);
        };

        const auto [extent, pixels] = render_text("A", {-12.0f, 24.0f});
        check(extent.x > 0.0f && extent.y > 0.0f, "drawText 返回排版尺寸");
        const int lit = nonBackgroundPixels(pixels);
        std::printf("文本像素数：%d\n", lit);
        check(lit > 20, "文本渲染出现非背景像素");
        // 文本在屏幕上半部：世界 y 越高，读回图像行号越小；上下颠倒会落到下半部
        std::size_t lit_y_sum = 0;
        int lit_count = 0;
        for (std::size_t y = 0; y < kSize; ++y) {
            for (std::size_t x = 0; x < kSize; ++x) {
                const std::size_t index = (y * kSize + x) * 4;
                if (pixels[index] != std::byte{0} || pixels[index + 1] != std::byte{0} ||
                    pixels[index + 2] != std::byte{0}) {
                    lit_y_sum += y;
                    ++lit_count;
                }
            }
        }
        check(lit_count > 0 && lit_y_sum / static_cast<std::size_t>(lit_count) < 26,
              "文本像素位于屏幕上半部（方向正确）");

        // UI 控件树：绝对定位、命中测试、按钮点击与滑杆拖动（纯 CPU）
        {
            ui::UiRoot root;
            // 世界坐标范围 [-32, 32]（正交相机 view_height = 64）
            root.setRect({-32.0f, -32.0f}, {64.0f, 64.0f});
            auto panel = std::make_unique<ui::Panel>();
            panel->setRect({12.0f, 12.0f}, {40.0f, 40.0f});
            int clicks = 0;
            auto button = std::make_unique<ui::Button>();
            button->setFont(&font)
                .setText("OK")
                .setOnClick([&clicks] { ++clicks; })
                .setRect({5.0f, 5.0f}, {20.0f, 10.0f});
            panel->add(std::move(button));
            root.add(std::move(panel));

            check(root.hitTest({-10.0f, -10.0f}) != nullptr, "命中测试返回元素");
            ui::Element* hit = root.hitTest({-10.0f, -10.0f});
            check(hit != nullptr && hit->size() == glm::vec2(20.0f, 10.0f),
                  "命中按钮（子元素覆盖面板）");
            check(root.hitTest({30.0f, 30.0f}) == nullptr, "UI 根不把自身作为命中");

            ui::Pointer pointer;
            pointer.position_ = {-10.0f, -10.0f};
            pointer.pressed_ = true;
            pointer.down_ = true;
            check(root.update(pointer), "UI 内按下被消费");
            check(root.captured() != nullptr, "按下捕获指针");
            check(clicks == 0, "按下不触发点击");
            pointer.pressed_ = false;
            pointer.down_ = false;
            pointer.released_ = true;
            check(root.update(pointer), "抬起被消费");
            check(clicks == 1, "按钮抬起触发回调");
            check(root.captured() == nullptr, "抬起释放捕获");

            // 按下后移出按钮再抬起：不触发（拖拽取消点击）
            pointer = {};
            pointer.position_ = {-10.0f, -10.0f};
            pointer.pressed_ = true;
            pointer.down_ = true;
            root.update(pointer);
            pointer.pressed_ = false;
            pointer.position_ = {30.0f, 30.0f};
            pointer.released_ = true;
            pointer.down_ = false;
            root.update(pointer);
            check(clicks == 1, "移出后抬起不触发点击");

            // 禁用按钮：命中落到面板，点击不触发
            hit->setEnabled(false);
            check(root.hitTest({-10.0f, -10.0f}) != hit, "禁用按钮不参与命中");
            pointer = {};
            pointer.position_ = {-10.0f, -10.0f};
            pointer.pressed_ = true;
            pointer.down_ = true;
            root.update(pointer);
            pointer.pressed_ = false;
            pointer.down_ = false;
            pointer.released_ = true;
            root.update(pointer);
            check(clicks == 1, "禁用按钮不触发点击");
            hit->setEnabled(true);

            // 滑杆：点击 50% 与拖动到 100%
            ui::UiRoot slider_root;
            slider_root.setRect({-32.0f, -32.0f}, {64.0f, 64.0f});
            int changes = 0;
            auto slider = std::make_unique<ui::Slider>(0.0f, 10.0f, 0.0f);
            slider->setRect({12.0f, 12.0f}, {20.0f, 8.0f});
            slider->setOnChange([&changes](float) { ++changes; });
            ui::Slider* slider_ptr = slider.get();
            slider_root.add(std::move(slider));

            pointer = {};
            pointer.position_ = {-10.0f, -16.0f};
            pointer.pressed_ = true;
            pointer.down_ = true;
            check(slider_root.update(pointer), "滑杆按下消费");
            check(std::abs(slider_ptr->value() - 5.0f) < 1e-4f, "滑杆点击 50% 位置");
            pointer.pressed_ = false;
            pointer.position_ = {0.0f, -16.0f};
            slider_root.update(pointer);
            check(std::abs(slider_ptr->value() - 10.0f) < 1e-4f, "滑杆拖到 100%");
            check(changes == 2, "滑杆变化回调次数");
            pointer.down_ = false;
            pointer.released_ = true;
            slider_root.update(pointer);
            check(!slider_ptr->dragging(), "抬起结束拖动");
        }

        // 键盘焦点与 Tab 导航
        {
            ui::UiRoot root;
            root.setRect({-32.0f, -32.0f}, {64.0f, 64.0f});
            auto panel = std::make_unique<ui::Panel>();
            panel->setRect({12.0f, 12.0f}, {40.0f, 40.0f});
            int key_clicks = 0;
            auto first = std::make_unique<ui::Button>();
            first->setFont(&font)
                .setText("A")
                .setOnClick([&key_clicks] { ++key_clicks; })
                .setRect({2.0f, 26.0f}, {16.0f, 10.0f});
            auto second = std::make_unique<ui::Button>();
            second->setFont(&font).setText("B").setRect({2.0f, 14.0f}, {16.0f, 10.0f});
            auto slider = std::make_unique<ui::Slider>(0.0f, 10.0f, 5.0f);
            slider->setRect({2.0f, 4.0f}, {16.0f, 4.0f});
            ui::Button* first_ptr = first.get();
            ui::Button* second_ptr = second.get();
            ui::Slider* slider_ptr = slider.get();
            panel->add(std::move(first));
            panel->add(std::move(second));
            panel->add(std::move(slider));
            root.add(std::move(panel));

            check(root.focused() == nullptr, "初始无焦点");
            check(root.handleKey(ui::KeyAction::Tab), "Tab 被消费");
            check(root.focused() == first_ptr, "Tab 聚焦第一个按钮");
            root.handleKey(ui::KeyAction::Tab);
            check(root.focused() == second_ptr, "Tab 聚焦第二个按钮");
            root.handleKey(ui::KeyAction::Tab);
            check(root.focused() == slider_ptr, "Tab 聚焦滑杆");
            root.handleKey(ui::KeyAction::Tab);
            check(root.focused() == first_ptr, "Tab 循环回到第一个");
            root.handleKey(ui::KeyAction::Tab, /*shift=*/true);
            check(root.focused() == slider_ptr, "Shift+Tab 反向循环");

            // Enter 激活焦点按钮
            root.setFocus(first_ptr);
            check(first_ptr->focused(), "setFocus 设置焦点标记");
            key_clicks = 0;
            check(root.handleKey(ui::KeyAction::Enter) && key_clicks == 1,
                  "Enter 激活按钮");

            // 方向键调整滑杆
            root.setFocus(slider_ptr);
            const float before = slider_ptr->value();
            check(root.handleKey(ui::KeyAction::Right), "方向键被滑杆消费");
            check(slider_ptr->value() > before, "右方向键增大滑杆值");
            check(root.handleKey(ui::KeyAction::Enter) == false, "滑杆不处理 Enter");

            // 点击可聚焦控件接管焦点
            root.setFocus(nullptr);
            check(root.focused() == nullptr, "清除焦点");
            ui::Pointer focus_pointer;
            // first 世界坐标：root(-32,-32) + panel(12,12) + 按钮(2,26)，
            // 尺寸 16x10，中心 (-10, 11)
            focus_pointer.position_ = {-10.0f, 11.0f};
            focus_pointer.pressed_ = true;
            focus_pointer.down_ = true;
            root.update(focus_pointer);
            check(root.focused() == first_ptr, "点击按钮接管焦点");
            focus_pointer.pressed_ = false;
            focus_pointer.down_ = false;
            focus_pointer.released_ = true;
            root.update(focus_pointer);

            // 禁用/不可见控件不进入焦点链
            first_ptr->setEnabled(false);
            root.setFocus(nullptr);
            root.handleKey(ui::KeyAction::Tab);
            check(root.focused() == second_ptr, "禁用按钮跳过焦点");
            second_ptr->setVisible(false);
            root.setFocus(nullptr);
            root.handleKey(ui::KeyAction::Tab);
            check(root.focused() == slider_ptr, "不可见按钮跳过焦点");
        }

        // 多行文本：Enter 插入换行、上下键按行移动、主动提交
        {
            ui::UiRoot root;
            auto field = std::make_unique<ui::TextField>();
            std::string submitted;
            field->setFont(&font)
                .setMultiline(true)
                .setOnSubmit([&submitted](const std::string& value) {
                    submitted = value;
                })
                .setRect({12.0f, 12.0f}, {40.0f, 30.0f});
            ui::TextField* field_ptr = field.get();
            root.add(std::move(field));
            root.setFocus(field_ptr);

            root.inputText("ab");
            root.handleKey(ui::KeyAction::Enter);
            root.inputText("cd");
            check(field_ptr->text() == "ab\ncd" && field_ptr->cursor() == 5,
                  "多行 Enter 插入换行");
            check(submitted.empty(), "多行 Enter 不提交");
            root.handleKey(ui::KeyAction::Up);
            check(field_ptr->cursor() == 2, "上键移到上一行行尾");
            root.handleKey(ui::KeyAction::Down);
            check(field_ptr->cursor() == 5, "下键回到下一行行尾");
            root.handleKey(ui::KeyAction::Up);
            root.handleKey(ui::KeyAction::Left);
            check(field_ptr->cursor() == 1, "行内左移光标");
            root.handleKey(ui::KeyAction::Down);
            check(field_ptr->cursor() == 4, "按列下移到下一行");
            field_ptr->submit();
            check(submitted == "ab\ncd", "主动提交多行文本");
        }

        // 虚拟化列表：可见范围、滚动与点击选择
        {
            ui::UiRoot root;
            root.setRect({-32.0f, -32.0f}, {64.0f, 64.0f});
            auto list = std::make_unique<ui::ListView>();
            list->setRect({12.0f, 12.0f}, {20.0f, 30.0f});  // 世界 (-20,-20)..(0,10)
            list->setItemHeight(10.0f);
            list->setItemCount(100);
            std::size_t selected = static_cast<std::size_t>(-1);
            list->setOnSelect([&selected](std::size_t index) { selected = index; });
            ui::ListView* list_ptr = list.get();
            root.add(std::move(list));

            const auto [first0, last0] = list_ptr->visibleRange();
            check(first0 == 97 && last0 == 100, "初始可见底部 3 项");
            list_ptr->setScrollOffset(10.0f);
            const auto [first1, last1] = list_ptr->visibleRange();
            check(first1 == 96 && last1 == 99, "滚动 10 后可见区间上移");
            check(list_ptr->maxScroll() == 970.0f, "列表滚动范围");
            check(list_ptr->visibleRange().second - list_ptr->visibleRange().first <= 4,
                  "可见项数量与视口一致（虚拟化）");

            // 世界 y=8 → 内容坐标 38（offset 10）→ 从底部第 3 项 → 索引 96
            ui::Pointer click;
            click.position_ = {-10.0f, 8.0f};
            click.pressed_ = true;
            click.down_ = true;
            check(root.update(click), "列表点击被消费");
            check(selected == 96, "点击顶部项选择索引 96");
            // 世界 y=-18 → 内容坐标 12 → 从底部第 1 项 → 索引 98
            click.pressed_ = false;
            click.down_ = false;
            click.released_ = true;
            root.update(click);
            click = {};
            click.position_ = {-10.0f, -18.0f};
            click.pressed_ = true;
            click.down_ = true;
            root.update(click);
            check(selected == 98, "点击底部项选择索引 98");
            check(list_ptr->selected() == 98, "列表记录选中项");

            // 滚轮滚动
            ui::Pointer wheel;
            wheel.position_ = {-10.0f, 0.0f};
            wheel.wheel_ = -5.0f;
            check(root.update(wheel), "列表滚轮被消费");
            check(list_ptr->scrollOffset() > 10.0f, "滚轮增大偏移");
        }

        // 滚动容器：内容偏移、裁剪命中与滚轮
        {
            ui::UiRoot root;
            root.setRect({-32.0f, -32.0f}, {64.0f, 64.0f});
            auto scroll = std::make_unique<ui::ScrollView>();
            scroll->setRect({12.0f, 12.0f}, {20.0f, 10.0f});  // 世界 (-20,-20)..(0,-10)
            scroll->setContentHeight(50.0f);
            auto item = std::make_unique<ui::Button>();
            item->setFont(&font).setText("Item").setRect({0.0f, 30.0f}, {20.0f, 8.0f});
            ui::ScrollView* scroll_ptr = scroll.get();
            ui::Button* item_ptr = item.get();
            scroll->add(std::move(item));
            root.add(std::move(scroll));

            check(scroll_ptr->maxScroll() == 40.0f, "滚动范围 = 内容高度 - 视口");
            check(root.hitTest({-10.0f, -15.0f}) != item_ptr,
                  "滚动前子元素在容器外不命中");
            scroll_ptr->setScrollOffset(30.0f);
            check(root.hitTest({-10.0f, -15.0f}) == item_ptr,
                  "滚动后子元素进入容器命中");
            check(root.hitTest({30.0f, 30.0f}) == nullptr, "容器外不命中");

            ui::Pointer wheel;
            wheel.position_ = {-10.0f, -15.0f};
            wheel.wheel_ = -10.0f;  // 向下滚
            check(root.update(wheel), "滚轮被 ScrollView 消费");
            check(std::abs(scroll_ptr->scrollOffset() - 40.0f) < 1e-5f,
                  "向下滚到最大偏移");
            wheel.wheel_ = 100.0f;  // 向上滚
            root.update(wheel);
            check(scroll_ptr->scrollOffset() == 0.0f, "向上滚回到顶部");
            wheel.position_ = {30.0f, 30.0f};
            wheel.wheel_ = -1.0f;
            check(!root.update(wheel), "容器外滚轮不消费");
        }

        // 文本输入框：焦点、UTF-8 输入、退格、光标与预编辑
        {
            ui::UiRoot root;
            root.setRect({-32.0f, -32.0f}, {64.0f, 64.0f});
            auto field = std::make_unique<ui::TextField>();
            std::string submitted;
            field->setFont(&font)
                .setPlaceholder("输入")
                .setOnSubmit([&submitted](const std::string& value) {
                    submitted = value;
                })
                .setRect({12.0f, 12.0f}, {40.0f, 14.0f});
            ui::TextField* field_ptr = field.get();
            root.add(std::move(field));

            // 点击聚焦（field 世界坐标 (-20,-20)..(20,-6)，中心 (0,-13)）
            ui::Pointer focus_pointer;
            focus_pointer.position_ = {0.0f, -13.0f};
            focus_pointer.pressed_ = true;
            focus_pointer.down_ = true;
            root.update(focus_pointer);
            check(root.focused() == field_ptr, "点击文本框聚焦");
            focus_pointer.pressed_ = false;
            focus_pointer.down_ = false;
            focus_pointer.released_ = true;
            root.update(focus_pointer);

            check(root.inputText("ab") && field_ptr->text() == "ab", "输入 ASCII");
            check(field_ptr->cursor() == 2, "光标在文本末尾");
            root.inputText("c");
            check(field_ptr->text() == "abc", "追加输入");
            root.handleKey(ui::KeyAction::Backspace);
            check(field_ptr->text() == "ab" && field_ptr->cursor() == 2, "退格删除");
            root.handleKey(ui::KeyAction::Left);
            check(field_ptr->cursor() == 1, "左移光标");
            root.inputText("X");
            check(field_ptr->text() == "aXb", "光标处插入");
            root.handleKey(ui::KeyAction::Right);
            root.handleKey(ui::KeyAction::Right);
            check(field_ptr->cursor() == 3, "右移到末尾");

            // UTF-8 多字节：插入 3 字节，退格整码点删除
            root.inputText("你");
            check(field_ptr->text().size() == 6 && field_ptr->cursor() == 6,
                  "UTF-8 文本与光标字节偏移");
            root.handleKey(ui::KeyAction::Backspace);
            check(field_ptr->text() == "aXb", "退格删除完整 UTF-8 码点");

            // 预编辑不进入文本，提交后清空
            check(root.inputEditing("ni"), "预编辑被消费");
            check(field_ptr->editing() == "ni" && field_ptr->text() == "aXb",
                  "预编辑不写入文本");
            root.inputText("你");
            check(field_ptr->text() == "aXb你" && field_ptr->editing().empty(),
                  "提交后清空预编辑");

            // 空间插入空格；回车提交
            root.handleKey(ui::KeyAction::Space);
            check(field_ptr->text() == "aXb你 ", "空格插入");
            check(root.handleKey(ui::KeyAction::Enter) && submitted == field_ptr->text(),
                  "回车提交当前文本");

            // 无焦点时输入不消费
            root.setFocus(nullptr);
            check(!root.inputText("x") && !root.inputEditing("y"),
                  "无焦点文本输入不消费");
        }

        // UI 绘制：面板背景 + 标签文字
        {
            ui::UiRoot root;
            root.setRect({-32.0f, -32.0f}, {64.0f, 64.0f});
            auto panel = std::make_unique<ui::Panel>();
            panel->setRect({12.0f, 22.0f}, {40.0f, 20.0f});
            panel->setColor({1.0f, 0.0f, 0.0f, 1.0f});
            auto label = std::make_unique<ui::Label>();
            label->setFont(&font)
                .setText("A")
                .setColor({1.0f, 1.0f, 1.0f, 1.0f})
                .setRect({2.0f, 3.0f}, {36.0f, 14.0f});
            panel->add(std::move(label));
            root.add(std::move(panel));

            const std::shared_ptr<gfx::Texture> white =
                gfx::Texture::createSolid(*device, glm::vec4(1.0f), false);
            rhi::RenderTarget* targets[] = {target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                 .alpha_ = 1.0f};
            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            commands.beginPass(pass);
            batch.begin(commands, camera, *white);
            root.draw(batch);
            batch.end();
            commands.endPass();
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> ui_pixels;
            device->readTexture(*target, ui_pixels);

            const auto pixel = [&](int x, int y, int c) {
                return static_cast<int>(ui_pixels[(y * kSize + x) * 4 + c]);
            };
            // 面板左侧区域（避开文字）应为红色
            check(pixel(20, 32, 0) > 200 && pixel(20, 32, 1) < 40,
                  "面板背景像素为红色");
            int white_pixels = 0;
            for (std::size_t i = 0; i + 3 < ui_pixels.size(); i += 4) {
                if (ui_pixels[i] > std::byte{200} && ui_pixels[i + 1] > std::byte{200} &&
                    ui_pixels[i + 2] > std::byte{200}) {
                    ++white_pixels;
                }
            }
            check(white_pixels > 10, "标签文字覆盖面板");
            check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
        }
    } catch (const std::exception& error) {
        std::printf("[FAIL] 字体测试异常：%s\n", error.what());
        ++g_failures;
    }

    if (g_failures == 0) {
        std::printf("[OK] 字体与 UI 全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
