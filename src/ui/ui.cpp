// 2D UI 控件树实现。

#include "ow/ui/ui.hpp"

#include "ow/gfx/sprite_batch.hpp"

#include <algorithm>
#include <utility>

namespace ow::ui {

namespace {

// 纯色矩形：使用 SpriteBatch 的默认纹理（调用方 begin 时传 1x1 白）
void drawRect(gfx::SpriteBatch& batch, const glm::vec2& center, const glm::vec2& size,
              const glm::vec4& color) {
    gfx::Sprite sprite;
    sprite.position_ = center;
    sprite.size_ = size;
    sprite.color_ = color;
    batch.draw(sprite);
}

// 与当前裁剪矩形求交：saved 宽或高 <= 0 表示没有父裁剪
glm::vec4 intersectClip(const glm::vec4& saved, const glm::vec4& clip) {
    if (saved.z <= 0.0f || saved.w <= 0.0f) {
        return clip;
    }
    const float min_x = std::max(clip.x, saved.x);
    const float min_y = std::max(clip.y, saved.y);
    const float max_x = std::min(clip.x + clip.z, saved.x + saved.z);
    const float max_y = std::min(clip.y + clip.w, saved.y + saved.w);
    return {min_x, min_y, std::max(max_x - min_x, 0.0f), std::max(max_y - min_y, 0.0f)};
}

bool isUtf8Continuation(char value) {
    return (static_cast<unsigned char>(value) & 0xC0U) == 0x80U;
}

std::size_t nextCursor(const std::string& text, std::size_t cursor) {
    if (cursor >= text.size()) {
        return text.size();
    }
    ++cursor;
    while (cursor < text.size() && isUtf8Continuation(text[cursor])) {
        ++cursor;
    }
    return cursor;
}

std::size_t prevCursor(const std::string& text, std::size_t cursor) {
    if (cursor == 0) {
        return 0;
    }
    --cursor;
    while (cursor > 0 && isUtf8Continuation(text[cursor])) {
        --cursor;
    }
    return cursor;
}

} // namespace

Element& Element::setRect(const glm::vec2& position, const glm::vec2& size) noexcept {
    position_ = position;
    size_ = glm::max(size, glm::vec2(0.0f));
    return *this;
}

glm::vec2 Element::worldPosition() const noexcept {
    if (parent_ != nullptr) {
        return parent_->worldPosition() + parent_->childScrollOffset() + position_;
    }
    return position_;
}

bool Element::contains(const glm::vec2& point) const noexcept {
    const glm::vec2 origin = worldPosition();
    return point.x >= origin.x && point.y >= origin.y && point.x <= origin.x + size_.x &&
           point.y <= origin.y + size_.y;
}

Element& Element::add(std::unique_ptr<Element> child) {
    child->parent_ = this;
    Element& reference = *child;
    children_.push_back(std::move(child));
    return reference;
}

Element* Element::hitTest(const glm::vec2& point) noexcept {
    if (!visible_ || !enabled_ || !contains(point)) {
        return nullptr;
    }
    // 后添加的在上层，先测
    for (auto it = children_.rbegin(); it != children_.rend(); ++it) {
        if (Element* hit = (*it)->hitTest(point); hit != nullptr) {
            return hit;
        }
    }
    return parent_ != nullptr ? this : nullptr;
}

void Element::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    drawChildren(batch);
}

void Element::drawChildren(gfx::SpriteBatch& batch) const {
    for (const std::unique_ptr<Element>& child : children_) {
        child->draw(batch);
    }
}

glm::vec2 Element::worldCenter() const noexcept {
    return worldPosition() + size_ * 0.5f;
}

void Panel::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    drawRect(batch, worldCenter(), size_, color_);
    drawChildren(batch);
}

void Image::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    if (texture_ != nullptr) {
        gfx::Sprite sprite;
        sprite.position_ = worldCenter();
        sprite.size_ = size_;
        sprite.color_ = tint_;
        sprite.uv_ = uv_;
        batch.draw(sprite, *texture_);
    }
    drawChildren(batch);
}

void Label::draw(gfx::SpriteBatch& batch) const {
    if (!visible_ || font_ == nullptr || text_.empty()) {
        return;
    }
    // 文本左上角 = 元素左上角（世界坐标 +Y 向上）
    const glm::vec2 origin = worldPosition() + glm::vec2(0.0f, size_.y);
    gfx::drawText(batch, *font_, text_, origin, color_, wrap_width_, scale_);
    drawChildren(batch);
}

bool Button::handleKey(KeyAction action) {
    if (!enabled_ || (action != KeyAction::Enter && action != KeyAction::Space)) {
        return false;
    }
    if (on_click_) {
        on_click_();
    }
    return true;
}

bool Button::onPointerDown(const Pointer& pointer) {
    if (!enabled_ || !contains(pointer.position_)) {
        return false;
    }
    pressed_ = true;
    return true;
}

void Button::onPointerUp(const Pointer& pointer) {
    if (!pressed_) {
        return;
    }
    pressed_ = false;
    if (enabled_ && contains(pointer.position_) && on_click_) {
        on_click_();
    }
}

void Button::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    glm::vec4 color = normal_color_;
    if (!enabled_) {
        color = pressed_color_;
    } else if (pressed_) {
        color = pressed_color_;
    } else if (hovered_ || focused_) {
        color = hover_color_;
    }
    drawRect(batch, worldCenter(), size_, color);
    if (font_ != nullptr && !text_.empty()) {
        const glm::vec2 extent = font_->measure(text_);
        const glm::vec2 center = worldCenter();
        const glm::vec2 origin = center + glm::vec2(-extent.x * 0.5f, extent.y * 0.5f);
        gfx::drawText(batch, *font_, text_, origin, text_color_);
    }
    drawChildren(batch);
}

Slider::Slider(float minimum, float maximum, float value) {
    minimum_ = minimum;
    maximum_ = maximum;
    setFocusable(true);
    setValue(value);
}

Slider& Slider::setValue(float value) noexcept {
    value_ = std::clamp(value, minimum_, maximum_);
    return *this;
}

void Slider::updateFromPointer(const Pointer& pointer) {
    const float width = std::max(size_.x, 1e-4f);
    const float t = std::clamp((pointer.position_.x - worldPosition().x) / width, 0.0f,
                               1.0f);
    const float next = minimum_ + t * (maximum_ - minimum_);
    if (next != value_) {
        value_ = next;
        if (on_change_) {
            on_change_(value_);
        }
    }
}

bool Slider::onPointerDown(const Pointer& pointer) {
    if (!enabled_ || !contains(pointer.position_)) {
        return false;
    }
    dragging_ = true;
    updateFromPointer(pointer);
    return true;
}

void Slider::onPointerMove(const Pointer& pointer) {
    if (dragging_) {
        updateFromPointer(pointer);
    }
}

void Slider::onPointerUp(const Pointer& /*pointer*/) {
    dragging_ = false;
}

bool Slider::handleKey(KeyAction action) {
    if (!enabled_ || (action != KeyAction::Left && action != KeyAction::Right)) {
        return false;
    }
    // 每次方向键调整范围的 2%，最少 0.01，避免零范围死循环
    const float range = maximum_ - minimum_;
    const float step = std::max(range * 0.02f, 0.01f);
    const float next = action == KeyAction::Right ? value_ + step : value_ - step;
    const float clamped = std::clamp(next, minimum_, maximum_);
    if (clamped != value_) {
        value_ = clamped;
        if (on_change_) {
            on_change_(value_);
        }
    }
    return true;
}

void Slider::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    const glm::vec2 origin = worldPosition();
    const float track_height = 6.0f;
    const float track_y = origin.y + size_.y * 0.5f - track_height * 0.5f;
    drawRect(batch, {origin.x + size_.x * 0.5f, track_y + track_height * 0.5f},
             {size_.x, track_height}, track_color_);
    const float range = maximum_ - minimum_;
    const float t = range > 0.0f ? (value_ - minimum_) / range : 0.0f;
    const float fill_width = size_.x * t;
    if (fill_width > 0.0f) {
        drawRect(batch, {origin.x + fill_width * 0.5f, track_y + track_height * 0.5f},
                 {fill_width, track_height}, fill_color_);
    }
    const float knob = 12.0f;
    const glm::vec4 knob_color =
        !enabled_ ? glm::vec4(0.5f, 0.5f, 0.55f, 1.0f)
                  : (focused_ ? glm::vec4(1.0f, 1.0f, 1.0f, 1.0f)
                              : glm::vec4(0.92f, 0.94f, 0.98f, 1.0f));
    drawRect(batch, {origin.x + size_.x * t, origin.y + size_.y * 0.5f},
             {knob, knob}, knob_color);
    drawChildren(batch);
}

ScrollView& ScrollView::setContentHeight(float height) noexcept {
    content_height_ = std::max(height, 0.0f);
    scroll_offset_ = std::clamp(scroll_offset_, 0.0f, maxScroll());
    return *this;
}

ScrollView& ScrollView::setScrollOffset(float offset) noexcept {
    scroll_offset_ = std::clamp(offset, 0.0f, maxScroll());
    return *this;
}

float ScrollView::maxScroll() const noexcept {
    return std::max(content_height_ - size_.y, 0.0f);
}

bool ScrollView::onScroll(float delta) {
    if (!enabled_ || delta == 0.0f || maxScroll() <= 0.0f) {
        return false;
    }
    // 滚轮向上为正：内容向下回滚（offset 减小）；向下滚动看到后面的内容
    const float next = std::clamp(scroll_offset_ - delta * scroll_step_, 0.0f,
                                  maxScroll());
    if (next == scroll_offset_) {
        return false;
    }
    scroll_offset_ = next;
    return true;
}

void ScrollView::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    drawRect(batch, worldCenter(), size_, glm::vec4(0.10f, 0.11f, 0.14f, 0.9f));
    // 裁剪与父级求交：嵌套 ScrollView 不会超出外层范围
    const glm::vec4 saved_clip = batch.clipRect();
    const glm::vec2 origin = worldPosition();
    batch.setClipRect(intersectClip(saved_clip, {origin.x, origin.y, size_.x, size_.y}));
    drawChildren(batch);
    batch.setClipRect(saved_clip);

    const float max_offset = maxScroll();
    if (max_offset > 0.0f) {
        const float track_x = origin.x + size_.x - 2.0f;
        drawRect(batch, {track_x, origin.y + size_.y * 0.5f}, {2.0f, size_.y},
                 glm::vec4(0.2f, 0.21f, 0.25f, 1.0f));
        const float thumb_height =
            std::max(size_.y * (size_.y / content_height_), 6.0f);
        const float t = scroll_offset_ / max_offset;
        const float thumb_y = origin.y + size_.y - thumb_height * 0.5f -
                              t * (size_.y - thumb_height);
        drawRect(batch, {track_x, thumb_y}, {2.0f, thumb_height},
                 glm::vec4(0.55f, 0.58f, 0.66f, 1.0f));
    }
}

ListView& ListView::setItemHeight(float height) noexcept {
    item_height_ = std::max(height, 1.0f);
    scroll_offset_ = std::clamp(scroll_offset_, 0.0f, maxScroll());
    return *this;
}

ListView& ListView::setItemCount(std::size_t count) noexcept {
    item_count_ = count;
    if (selected_ >= item_count_) {
        selected_ = static_cast<std::size_t>(-1);
    }
    scroll_offset_ = std::clamp(scroll_offset_, 0.0f, maxScroll());
    return *this;
}

ListView& ListView::setScrollOffset(float offset) noexcept {
    scroll_offset_ = std::clamp(offset, 0.0f, maxScroll());
    return *this;
}

float ListView::maxScroll() const noexcept {
    return std::max(contentHeight() - size_.y, 0.0f);
}

std::pair<std::size_t, std::size_t> ListView::visibleRange() const noexcept {
    if (item_count_ == 0 || item_height_ <= 0.0f) {
        return {0, 0};
    }
    // 内容坐标以底部为 0：项 i 的顶部 = (count - i) * h，底部 = (count - i - 1) * h；
    // 视口覆盖 [offset, offset + 自身高度)
    const float top = scroll_offset_ + size_.y;
    const std::size_t first = static_cast<std::size_t>(
        std::max(0.0f, std::floor(item_count_ - top / item_height_)));
    const std::size_t last = std::min(
        item_count_, static_cast<std::size_t>(
                         std::ceil(item_count_ - scroll_offset_ / item_height_)));
    return {std::min(first, item_count_), std::max(first, last)};
}

bool ListView::onScroll(float delta) {
    if (!enabled_ || delta == 0.0f || maxScroll() <= 0.0f) {
        return false;
    }
    const float next = std::clamp(scroll_offset_ - delta * 24.0f, 0.0f, maxScroll());
    if (next == scroll_offset_) {
        return false;
    }
    scroll_offset_ = next;
    return true;
}

bool ListView::onPointerDown(const Pointer& pointer) {
    if (!enabled_ || !contains(pointer.position_)) {
        return false;
    }
    // 内容坐标以底部为 0，项 index 的底部在 (count-1-index)*h
    const std::size_t from_bottom = static_cast<std::size_t>(
        (scroll_offset_ + pointer.position_.y - worldPosition().y) / item_height_);
    if (from_bottom >= item_count_) {
        return true;
    }
    const std::size_t index = item_count_ - 1 - from_bottom;
    selected_ = index;
    if (on_select_) {
        on_select_(index);
    }
    return true;
}

void ListView::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    drawRect(batch, worldCenter(), size_, glm::vec4(0.09f, 0.10f, 0.13f, 0.95f));
    const glm::vec2 origin = worldPosition();
    const glm::vec4 saved_clip = batch.clipRect();
    batch.setClipRect(intersectClip(saved_clip, {origin.x, origin.y, size_.x, size_.y}));
    const auto [first, last] = visibleRange();
    for (std::size_t index = first; index < last; ++index) {
        const float item_bottom =
            origin.y + (static_cast<float>(item_count_ - index - 1) * item_height_) -
            scroll_offset_;
        const glm::vec2 item_origin{origin.x, item_bottom};
        if (index == selected_) {
            drawRect(batch, {origin.x + size_.x * 0.5f, item_bottom + item_height_ * 0.5f},
                     {size_.x - 2.0f, item_height_ - 1.0f},
                     glm::vec4(0.22f, 0.28f, 0.42f, 1.0f));
        }
        if (item_builder_) {
            item_builder_(index, item_origin, {size_.x, item_height_}, batch);
        }
    }
    batch.setClipRect(saved_clip);
    if (maxScroll() > 0.0f) {
        const float track_x = origin.x + size_.x - 2.0f;
        drawRect(batch, {track_x, origin.y + size_.y * 0.5f}, {2.0f, size_.y},
                 glm::vec4(0.2f, 0.21f, 0.25f, 1.0f));
        const float thumb_height =
            std::max(size_.y * (size_.y / contentHeight()), 6.0f);
        const float t = scroll_offset_ / maxScroll();
        const float thumb_y = origin.y + size_.y - thumb_height * 0.5f -
                              t * (size_.y - thumb_height);
        drawRect(batch, {track_x, thumb_y}, {2.0f, thumb_height},
                 glm::vec4(0.55f, 0.58f, 0.66f, 1.0f));
    }
}

TextField& TextField::setText(std::string text) {
    text_ = std::move(text);
    cursor_ = text_.size();
    editing_.clear();
    return *this;
}

void TextField::submit() const {
    if (on_submit_) {
        on_submit_(text_);
    }
}

namespace {

// 光标所在行的行首字节偏移（最近一个 \n 之后）
std::size_t lineStart(const std::string& text, std::size_t cursor) {
    const std::size_t newline = text.rfind('\n', cursor == 0 ? 0 : cursor - 1);
    return newline == std::string::npos ? 0 : newline + 1;
}

// 光标所在行的行尾字节偏移（下一个 \n 之前）
std::size_t lineEnd(const std::string& text, std::size_t cursor) {
    const std::size_t newline = text.find('\n', cursor);
    return newline == std::string::npos ? text.size() : newline;
}

} // namespace

bool TextField::handleKey(KeyAction action) {
    if (!enabled_) {
        return false;
    }
    switch (action) {
        case KeyAction::Backspace: {
            if (cursor_ == 0) {
                return true;
            }
            const std::size_t previous = prevCursor(text_, cursor_);
            text_.erase(previous, cursor_ - previous);
            cursor_ = previous;
            editing_.clear();
            return true;
        }
        case KeyAction::Left:
            cursor_ = prevCursor(text_, cursor_);
            return true;
        case KeyAction::Right:
            cursor_ = nextCursor(text_, cursor_);
            return true;
        case KeyAction::Space:
            text_.insert(cursor_, " ");
            ++cursor_;
            editing_.clear();
            return true;
        case KeyAction::Enter:
            if (multiline_) {
                text_.insert(cursor_, "\n");
                ++cursor_;
                editing_.clear();
            } else {
                submit();
            }
            return true;
        case KeyAction::Up: {
            if (!multiline_) {
                return false;
            }
            const std::size_t start = lineStart(text_, cursor_);
            if (start == 0) {
                return true;
            }
            const std::size_t column = cursor_ - start;
            const std::size_t previous_end = start - 1;  // 上一行的 \n
            const std::size_t previous_start = lineStart(text_, previous_end);
            const std::size_t previous_length = previous_end - previous_start;
            cursor_ = previous_start + std::min(column, previous_length);
            return true;
        }
        case KeyAction::Down: {
            if (!multiline_) {
                return false;
            }
            const std::size_t end = lineEnd(text_, cursor_);
            if (end >= text_.size()) {
                return true;
            }
            const std::size_t column = cursor_ - lineStart(text_, cursor_);
            const std::size_t next_start = end + 1;
            const std::size_t next_end = lineEnd(text_, next_start);
            cursor_ = next_start + std::min(column, next_end - next_start);
            return true;
        }
        default:
            return false;
    }
}

bool TextField::handleText(std::string_view text) {
    if (!enabled_ || text.empty()) {
        return true;
    }
    text_.insert(cursor_, text);
    cursor_ += text.size();
    editing_.clear();
    return true;
}

bool TextField::handleEditing(std::string_view text) {
    if (!enabled_) {
        return false;
    }
    editing_.assign(text);
    return true;
}

void TextField::draw(gfx::SpriteBatch& batch) const {
    if (!visible_) {
        return;
    }
    const glm::vec4 background =
        focused_ ? glm::vec4(0.16f, 0.18f, 0.23f, 1.0f) : glm::vec4(0.12f, 0.13f, 0.17f, 1.0f);
    drawRect(batch, worldCenter(), size_, background);
    if (font_ == nullptr) {
        return;
    }
    const glm::vec2 origin = worldPosition();
    const float baseline_offset = (size_.y - font_->lineHeight()) * 0.5f;
    const glm::vec2 text_origin = origin + glm::vec2(6.0f, size_.y - baseline_offset);
    const glm::vec4 text_color =
        enabled_ ? glm::vec4(0.93f, 0.94f, 0.97f, 1.0f)
                 : glm::vec4(0.55f, 0.56f, 0.6f, 1.0f);
    if (text_.empty() && editing_.empty() && !placeholder_.empty()) {
        gfx::drawText(batch, *font_, placeholder_, text_origin,
                      glm::vec4(0.55f, 0.56f, 0.6f, 1.0f));
    } else {
        gfx::drawText(batch, *font_, text_, text_origin, text_color);
        if (!editing_.empty()) {
            const glm::vec2 editing_origin =
                text_origin + glm::vec2(font_->measure(text_.substr(0, cursor_)).x, 0.0f);
            gfx::drawText(batch, *font_, editing_, editing_origin,
                          glm::vec4(0.75f, 0.78f, 0.85f, 1.0f));
        }
    }
    if (focused_) {
        const std::string_view before_cursor(text_.data(), cursor_);
        const std::size_t line = static_cast<std::size_t>(
            std::count(before_cursor.begin(), before_cursor.end(), '\n'));
        const std::size_t last_newline = before_cursor.rfind('\n');
        const std::string_view line_prefix =
            last_newline == std::string_view::npos
                ? before_cursor
                : before_cursor.substr(last_newline + 1);
        const float cursor_x = text_origin.x + font_->measure(line_prefix).x;
        const float cursor_y = text_origin.y - font_->ascent() -
                               static_cast<float>(line) * font_->lineHeight() +
                               font_->lineHeight() * 0.5f;
        drawRect(batch, {cursor_x + 0.75f, cursor_y}, {1.5f, font_->lineHeight()},
                 glm::vec4(0.95f, 0.96f, 1.0f, 1.0f));
    }
    drawChildren(batch);
}

bool UiRoot::update(const Pointer& pointer) {
    Element* target = hitTest(pointer.position_);
    // 悬停状态切换（只记录最上层命中元素）
    if (hovered_ != nullptr && hovered_ != target) {
        hovered_->hovered_ = false;
    }
    if (target != nullptr) {
        target->hovered_ = true;
    }
    hovered_ = target;

    bool consumed = target != nullptr;
    if (pointer.pressed_ && captured_ == nullptr && target != nullptr) {
        // 点击可聚焦控件时接管键盘焦点
        if (target->focusable_ && target->enabled_) {
            setFocus(target);
        }
        if (target->onPointerDown(pointer)) {
            captured_ = target;
        }
    }
    if (captured_ != nullptr) {
        if (pointer.down_) {
            captured_->onPointerMove(pointer);
        }
        if (pointer.released_) {
            captured_->onPointerUp(pointer);
            captured_ = nullptr;
        }
        consumed = true;
    }
    // 滚轮从指针命中元素向上冒泡，最近的 ScrollView 消费
    if (pointer.wheel_ != 0.0f && target != nullptr) {
        for (Element* element = target; element != nullptr; element = element->parent_) {
            if (element->onScroll(pointer.wheel_)) {
                consumed = true;
                break;
            }
        }
    }
    return consumed;
}

void UiRoot::setFocus(Element* element) {
    if (element != nullptr && (!element->focusable_ || !element->enabled_)) {
        return;
    }
    if (focused_ == element) {
        return;
    }
    if (focused_ != nullptr) {
        focused_->focused_ = false;
    }
    focused_ = element;
    if (focused_ != nullptr) {
        focused_->focused_ = true;
    }
}

void UiRoot::collectFocusable(Element& element, std::vector<Element*>& out) {
    if (!element.visible_) {
        return;
    }
    if (element.focusable_ && element.enabled_) {
        out.push_back(&element);
    }
    for (const std::unique_ptr<Element>& child : element.children_) {
        collectFocusable(*child, out);
    }
}

void UiRoot::focusNext(bool reverse) {
    focus_chain_.clear();
    collectFocusable(*this, focus_chain_);
    if (focus_chain_.empty()) {
        setFocus(nullptr);
        return;
    }
    if (focused_ == nullptr) {
        setFocus(reverse ? focus_chain_.back() : focus_chain_.front());
        return;
    }
    const auto it = std::find(focus_chain_.begin(), focus_chain_.end(), focused_);
    if (it == focus_chain_.end()) {
        // 焦点元素已不在树/不可用：从头开始
        setFocus(reverse ? focus_chain_.back() : focus_chain_.front());
        return;
    }
    const std::ptrdiff_t index =
        static_cast<std::ptrdiff_t>(std::distance(focus_chain_.begin(), it));
    const std::ptrdiff_t count = static_cast<std::ptrdiff_t>(focus_chain_.size());
    const std::ptrdiff_t next = reverse ? (index - 1 + count) % count : (index + 1) % count;
    setFocus(focus_chain_[static_cast<std::size_t>(next)]);
}

bool UiRoot::handleKey(KeyAction action, bool shift) {
    if (action == KeyAction::Tab) {
        focusNext(shift);
        return true;
    }
    if (focused_ == nullptr || !focused_->visible_ || !focused_->enabled_) {
        return false;
    }
    return focused_->handleKey(action);
}

bool UiRoot::inputText(std::string_view text) {
    if (focused_ == nullptr || !focused_->visible_ || !focused_->enabled_) {
        return false;
    }
    return focused_->handleText(text);
}

bool UiRoot::inputEditing(std::string_view text) {
    if (focused_ == nullptr || !focused_->visible_ || !focused_->enabled_) {
        return false;
    }
    return focused_->handleEditing(text);
}

} // namespace ow::ui
