// 2D UI：保留模式控件树、绝对定位、指针命中与事件路由。
// 职责：面板/标签/按钮/滑杆的最小控件集，绘制复用 SpriteBatch 与 Font。
// 设计：
//   - 坐标是 2D 世界坐标（+Y 向上，与 Camera::setOrthographic 一致），
//     元素 position_ 为左下角，子元素位置相对父元素累加
//   - 控件按添加顺序绘制，后添加的覆盖在上；命中测试从上层往下
//   - 指针事件由 UiRoot::update 分发：按下命中元素后捕获指针，直到抬起
//   - 绘制只依赖 SpriteBatch（默认纹理画纯色）与 Font（文字）
// 线程安全：限主线程。

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/font.hpp"

namespace ow::gfx {
class SpriteBatch;
class Texture;
} // namespace ow::gfx

namespace ow::ui {

// 键盘动作：应用把 Input 的按键映射成这些语义动作后交给 UiRoot
enum class KeyAction { Tab, Enter, Space, Left, Right, Up, Down, Backspace };

// 指针状态：pressed/released 表示本帧的边沿，down 表示当前按住
struct Pointer {
    glm::vec2 position_{0.0f};
    bool down_ = false;
    bool pressed_ = false;
    bool released_ = false;
    // 本帧滚轮增量（向上为正），转发给指针下方最近的 ScrollView
    float wheel_ = 0.0f;
};

class UiRoot;

class Element {
    friend class UiRoot;  // 根节点维护悬停状态
public:
    virtual ~Element() = default;
    Element(const Element&) = delete;
    Element& operator=(const Element&) = delete;

    // 位置为相对父元素的左下角；尺寸为世界单位
    Element& setRect(const glm::vec2& position, const glm::vec2& size) noexcept;
    [[nodiscard]] const glm::vec2& position() const noexcept { return position_; }
    [[nodiscard]] const glm::vec2& size() const noexcept { return size_; }
    [[nodiscard]] glm::vec2 worldPosition() const noexcept;
    // 子元素绘制/命中偏移（ScrollView 覆盖为滚动量），默认 0
    [[nodiscard]] virtual glm::vec2 childScrollOffset() const noexcept {
        return glm::vec2(0.0f);
    }
    [[nodiscard]] bool contains(const glm::vec2& point) const noexcept;

    Element& setVisible(bool visible) noexcept {
        visible_ = visible;
        return *this;
    }
    [[nodiscard]] bool visible() const noexcept { return visible_; }
    Element& setEnabled(bool enabled) noexcept {
        enabled_ = enabled;
        return *this;
    }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] bool hovered() const noexcept { return hovered_; }
    [[nodiscard]] bool focused() const noexcept { return focused_; }

    // 可聚焦控件参与 Tab 焦点链（按钮/滑杆默认开启，容器默认关闭）
    Element& setFocusable(bool focusable) noexcept {
        focusable_ = focusable;
        return *this;
    }
    [[nodiscard]] bool focusable() const noexcept { return focusable_; }

    // 添加子元素（拥有所有权）；返回引用便于链式设置
    Element& add(std::unique_ptr<Element> child);

    // 命中测试：返回最上层（最后添加）可见且启用的元素；point 为世界坐标。
    // 没有父节点的根节点不把自身作为命中结果（避免全屏根吞掉全部输入）。
    [[nodiscard]] Element* hitTest(const glm::vec2& point) noexcept;

    // 事件回调：返回 true 表示消费，UiRoot 会捕获指针到抬起
    virtual bool onPointerDown(const Pointer& /*pointer*/) { return false; }
    virtual void onPointerMove(const Pointer& /*pointer*/) {}
    virtual void onPointerUp(const Pointer& /*pointer*/) {}
    // 焦点控件接收语义按键；返回 true 表示消费
    virtual bool handleKey(KeyAction /*action*/) { return false; }
    // 系统输入法提交的 UTF-8 文本（焦点控件接收）；返回 true 表示消费
    virtual bool handleText(std::string_view /*text*/) { return false; }
    // 输入法预编辑文本变化（焦点控件接收）；返回 true 表示消费
    virtual bool handleEditing(std::string_view /*text*/) { return false; }
    // 滚轮：指针下方元素优先，未消费时冒泡到父级；返回 true 表示消费
    virtual bool onScroll(float /*delta*/) { return false; }

    // 绘制自身与子元素；调用方需已 SpriteBatch::begin（默认纹理建议 1x1 白色）
    virtual void draw(gfx::SpriteBatch& batch) const;

protected:
    Element() = default;

    // 子类绘制用：世界坐标矩形中心与尺寸
    [[nodiscard]] glm::vec2 worldCenter() const noexcept;
    void drawChildren(gfx::SpriteBatch& batch) const;

    glm::vec2 position_{0.0f};
    glm::vec2 size_{0.0f};
    bool visible_ = true;
    bool enabled_ = true;
    Element* parent_ = nullptr;
    std::vector<std::unique_ptr<Element>> children_;
    bool hovered_ = false;
    bool pressed_ = false;
    bool focused_ = false;
    bool focusable_ = false;
};

// 纯色面板：作为容器与背景
class Panel final : public Element {
public:
    Panel& setColor(const glm::vec4& color) noexcept {
        color_ = color;
        return *this;
    }
    void draw(gfx::SpriteBatch& batch) const override;

private:
    glm::vec4 color_{0.12f, 0.13f, 0.16f, 0.92f};
};

// 图片：引用外部纹理（不拥有），可指定 UV 子矩形与着色
class Image final : public Element {
public:
    Image& setTexture(gfx::Texture* texture) noexcept {
        texture_ = texture;
        return *this;
    }
    Image& setUv(const glm::vec4& uv) noexcept {
        uv_ = uv;
        return *this;
    }
    Image& setTint(const glm::vec4& tint) noexcept {
        tint_ = tint;
        return *this;
    }
    void draw(gfx::SpriteBatch& batch) const override;

private:
    gfx::Texture* texture_ = nullptr;
    glm::vec4 uv_{0.0f, 0.0f, 1.0f, 1.0f};
    glm::vec4 tint_{1.0f};
};

// 文本标签：左上角对齐元素左上角，支持 \n 与自动换行
class Label final : public Element {
public:
    Label& setFont(gfx::Font* font) noexcept {
        font_ = font;
        return *this;
    }
    Label& setText(std::string text) {
        text_ = std::move(text);
        return *this;
    }
    Label& setColor(const glm::vec4& color) noexcept {
        color_ = color;
        return *this;
    }
    Label& setScale(float scale) noexcept {
        scale_ = scale;
        return *this;
    }
    Label& setWrapWidth(float width) noexcept {
        wrap_width_ = width;
        return *this;
    }
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    void draw(gfx::SpriteBatch& batch) const override;

private:
    gfx::Font* font_ = nullptr;
    std::string text_;
    glm::vec4 color_{0.92f, 0.93f, 0.95f, 1.0f};
    float scale_ = 1.0f;
    float wrap_width_ = 0.0f;
};

// 按钮：悬停/按压变色，抬起时指针仍在按钮内触发回调
class Button final : public Element {
public:
    Button() { setFocusable(true); }

    Button& setFont(gfx::Font* font) noexcept {
        font_ = font;
        return *this;
    }
    Button& setText(std::string text) {
        text_ = std::move(text);
        return *this;
    }
    Button& setOnClick(std::function<void()> callback) {
        on_click_ = std::move(callback);
        return *this;
    }
    [[nodiscard]] const std::string& text() const noexcept { return text_; }

    bool onPointerDown(const Pointer& pointer) override;
    void onPointerUp(const Pointer& pointer) override;
    bool handleKey(KeyAction action) override;
    void draw(gfx::SpriteBatch& batch) const override;

private:
    gfx::Font* font_ = nullptr;
    std::string text_;
    std::function<void()> on_click_;
    glm::vec4 normal_color_{0.2f, 0.22f, 0.27f, 1.0f};
    glm::vec4 hover_color_{0.26f, 0.29f, 0.36f, 1.0f};
    glm::vec4 pressed_color_{0.16f, 0.18f, 0.22f, 1.0f};
    glm::vec4 text_color_{0.95f, 0.96f, 0.98f, 1.0f};
};

// 滑杆：水平拖动，值域 [min, max]
class Slider final : public Element {
public:
    Slider(float minimum, float maximum, float value = 0.0f);

    [[nodiscard]] float value() const noexcept { return value_; }
    Slider& setValue(float value) noexcept;
    Slider& setOnChange(std::function<void(float)> callback) {
        on_change_ = std::move(callback);
        return *this;
    }
    [[nodiscard]] bool dragging() const noexcept { return dragging_; }

    bool onPointerDown(const Pointer& pointer) override;
    void onPointerMove(const Pointer& pointer) override;
    void onPointerUp(const Pointer& pointer) override;
    bool handleKey(KeyAction action) override;
    void draw(gfx::SpriteBatch& batch) const override;

private:
    void updateFromPointer(const Pointer& pointer);

    float minimum_ = 0.0f;
    float maximum_ = 1.0f;
    float value_ = 0.0f;
    bool dragging_ = false;
    std::function<void(float)> on_change_;
    glm::vec4 track_color_{0.16f, 0.17f, 0.21f, 1.0f};
    glm::vec4 fill_color_{0.35f, 0.52f, 0.85f, 1.0f};
};

// 滚动容器：内容高度超过自身时滚轮滚动，子元素按偏移绘制并裁剪到容器矩形
class ScrollView final : public Element {
public:
    ScrollView() { setFocusable(true); }

    // 内容总高度（世界单位）；maxScroll = max(0, contentHeight - 自身高度)
    ScrollView& setContentHeight(float height) noexcept;
    ScrollView& setScrollOffset(float offset) noexcept;
    [[nodiscard]] float scrollOffset() const noexcept { return scroll_offset_; }
    [[nodiscard]] float contentHeight() const noexcept { return content_height_; }
    [[nodiscard]] float maxScroll() const noexcept;

    [[nodiscard]] glm::vec2 childScrollOffset() const noexcept override {
        return glm::vec2(0.0f, -scroll_offset_);
    }
    bool onScroll(float delta) override;
    void draw(gfx::SpriteBatch& batch) const override;

private:
    float content_height_ = 0.0f;
    float scroll_offset_ = 0.0f;
    float scroll_step_ = 24.0f;
};

// 列表：固定项高的虚拟化列表，只绘制/命中可见项
class ListView final : public Element {
public:
    ListView() { setFocusable(true); }

    ListView& setItemHeight(float height) noexcept;
    ListView& setItemCount(std::size_t count) noexcept;
    ListView& setScrollOffset(float offset) noexcept;
    // 每项绘制回调：index、世界坐标左上角、项尺寸
    ListView& setItemBuilder(
        std::function<void(std::size_t index, const glm::vec2& origin,
                           const glm::vec2& size, gfx::SpriteBatch& batch)> builder) {
        item_builder_ = std::move(builder);
        return *this;
    }
    ListView& setOnSelect(std::function<void(std::size_t)> callback) {
        on_select_ = std::move(callback);
        return *this;
    }

    [[nodiscard]] std::size_t itemCount() const noexcept { return item_count_; }
    [[nodiscard]] float itemHeight() const noexcept { return item_height_; }
    [[nodiscard]] float scrollOffset() const noexcept { return scroll_offset_; }
    [[nodiscard]] float contentHeight() const noexcept {
        return static_cast<float>(item_count_) * item_height_;
    }
    [[nodiscard]] float maxScroll() const noexcept;
    // 可见项区间 [first, last)：虚拟化后绘制/命中的索引范围
    [[nodiscard]] std::pair<std::size_t, std::size_t> visibleRange() const noexcept;
    [[nodiscard]] std::size_t selected() const noexcept { return selected_; }

    [[nodiscard]] glm::vec2 childScrollOffset() const noexcept override {
        return glm::vec2(0.0f, -scroll_offset_);
    }
    bool onScroll(float delta) override;
    bool onPointerDown(const Pointer& pointer) override;
    void draw(gfx::SpriteBatch& batch) const override;

private:
    float item_height_ = 20.0f;
    std::size_t item_count_ = 0;
    float scroll_offset_ = 0.0f;
    std::size_t selected_ = static_cast<std::size_t>(-1);
    std::function<void(std::size_t, const glm::vec2&, const glm::vec2&,
                       gfx::SpriteBatch&)>
        item_builder_;
    std::function<void(std::size_t)> on_select_;
};

// 单行文本输入框：焦点时接收系统输入法文本，支持退格与左右光标移动
class TextField final : public Element {
public:
    TextField() { setFocusable(true); }

    TextField& setFont(gfx::Font* font) noexcept {
        font_ = font;
        return *this;
    }
    TextField& setText(std::string text);
    // 多行：Enter 插入换行而不是提交；上下键按行移动光标
    TextField& setMultiline(bool multiline) noexcept {
        multiline_ = multiline;
        return *this;
    }
    [[nodiscard]] bool multiline() const noexcept { return multiline_; }
    // 多行模式下由应用主动提交（Enter 不触发 onSubmit）
    void submit() const;
    TextField& setPlaceholder(std::string text) {
        placeholder_ = std::move(text);
        return *this;
    }
    TextField& setOnSubmit(std::function<void(const std::string&)> callback) {
        on_submit_ = std::move(callback);
        return *this;
    }
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    // 光标（UTF-8 字节偏移，始终位于码点边界）
    [[nodiscard]] std::size_t cursor() const noexcept { return cursor_; }
    [[nodiscard]] const std::string& editing() const noexcept { return editing_; }

    bool handleKey(KeyAction action) override;
    bool handleText(std::string_view text) override;
    bool handleEditing(std::string_view text) override;
    void draw(gfx::SpriteBatch& batch) const override;

private:
    gfx::Font* font_ = nullptr;
    std::string text_;
    std::string placeholder_;
    std::string editing_;  // 当前输入法预编辑串（不进入 text_）
    std::size_t cursor_ = 0;
    bool multiline_ = false;
    std::function<void(const std::string&)> on_submit_;
};

// UI 根节点：分发指针事件、管理捕获/悬停/焦点与 Tab 导航
class UiRoot final : public Element {
public:
    // 每帧调用一次（绘制前）；返回 true 表示指针被 UI 消费，应用应屏蔽游戏输入
    bool update(const Pointer& pointer);

    // 焦点控件接收语义按键（Enter/Space 激活按钮，左右键调滑杆或移动光标）。
    // Tab 由根节点处理：shift=true 反向循环。返回 true 表示按键被消费。
    bool handleKey(KeyAction action, bool shift = false);
    // 系统输入法文本转发给焦点控件；返回 true 表示消费
    bool inputText(std::string_view text);
    bool inputEditing(std::string_view text);

    // 直接设置焦点（nullptr 清除）；元素必须已在树中
    void setFocus(Element* element);
    [[nodiscard]] Element* focused() const noexcept { return focused_; }
    // Tab 顺序的下一个/上一个可聚焦元素（深度优先，可见且启用）
    void focusNext(bool reverse = false);

    // 指针捕获元素（按住期间）
    [[nodiscard]] Element* captured() const noexcept { return captured_; }


    void draw(gfx::SpriteBatch& batch) const override { Element::draw(batch); }

private:
    Element* hovered_ = nullptr;
    Element* captured_ = nullptr;
    Element* focused_ = nullptr;
    std::vector<Element*> focus_chain_;  // 复用缓冲
    void collectFocusable(Element& element, std::vector<Element*>& out);
};

} // namespace ow::ui
