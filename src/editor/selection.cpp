// 多选集合实现：顺序保持插入序，主选中可回退。

#include "ow/editor/selection.hpp"

#include <algorithm>

namespace ow::editor {

void Selection::select(life::Handle<scene::Entity> handle) {
    items_.clear();
    items_.push_back(handle);
    primary_ = handle;
}

void Selection::toggle(life::Handle<scene::Entity> handle) {
    const auto it = std::find(items_.begin(), items_.end(), handle);
    if (it != items_.end()) {
        items_.erase(it);
        if (primary_.has_value() && *primary_ == handle) {
            primary_.reset();
            if (!items_.empty()) {
                primary_ = items_.back();
            }
        }
        return;
    }
    items_.push_back(handle);
    primary_ = handle;
}

void Selection::clear() noexcept {
    items_.clear();
    primary_.reset();
}

bool Selection::contains(life::Handle<scene::Entity> handle) const noexcept {
    return std::find(items_.begin(), items_.end(), handle) != items_.end();
}

void Selection::prune(const std::function<bool(life::Handle<scene::Entity>)>& alive) {
    items_.erase(std::remove_if(items_.begin(), items_.end(),
                                [&](life::Handle<scene::Entity> handle) {
                                    return !alive(handle);
                                }),
                 items_.end());
    if (primary_.has_value() && !contains(*primary_)) {
        primary_.reset();
        if (!items_.empty()) {
            primary_ = items_.back();
        }
    }
}

} // namespace ow::editor
