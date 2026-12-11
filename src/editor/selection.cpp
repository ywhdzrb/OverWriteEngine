// 多选集合实现：顺序保持插入序，主选中可回退。

#include "ow/editor/selection.hpp"

#include <algorithm>

namespace ow::editor {

void Selection::select(life::Handle<scene::Entity> handle) {
    items_.clear();
    items_.push_back(handle);
    primary_ = handle;
}

void Selection::add(life::Handle<scene::Entity> handle) {
    if (contains(handle)) {
        return;
    }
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



std::vector<life::Handle<scene::Entity>> selectionRoots(const scene::Scene& scene,
                                                        const Selection& selection) {
    std::vector<life::Handle<scene::Entity>> roots;
    roots.reserve(selection.items().size());
    for (const auto handle : selection.items()) {
        bool has_selected_ancestor = false;
        std::optional<life::Handle<scene::Entity>> cursor = scene.parentOf(handle);
        for (std::size_t guard = 0; cursor.has_value() && guard < 4096; ++guard) {
            if (selection.contains(*cursor)) {
                has_selected_ancestor = true;
                break;
            }
            cursor = scene.parentOf(*cursor);
        }
        if (!has_selected_ancestor) {
            roots.push_back(handle);
        }
    }
    return roots;
}

void boxSelect(scene::Scene& scene, const glm::mat4& view_projection,
               const glm::vec2& rect_min, const glm::vec2& rect_max,
               const glm::vec2& viewport_size, Selection& selection, bool additive) {
    const glm::vec2 minimum(std::min(rect_min.x, rect_max.x),
                            std::min(rect_min.y, rect_max.y));
    const glm::vec2 maximum(std::max(rect_min.x, rect_max.x),
                            std::max(rect_min.y, rect_max.y));
    if (!additive) {
        selection.clear();
    }
    // 零面积拖拽不选择任何实体
    if (maximum.x - minimum.x <= 0.0f || maximum.y - minimum.y <= 0.0f) {
        return;
    }
    scene.forEachEntity([&](life::Handle<scene::Entity> handle, scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        const glm::vec3 world_position = glm::vec3(scene.worldMatrix(handle)[3]);
        const glm::vec4 clip = view_projection * glm::vec4(world_position, 1.0f);
        if (clip.w <= 1e-6f) {
            return;  // 相机后方
        }
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        if (ndc.z < 0.0f || ndc.z > 1.0f) {
            return;
        }
        const glm::vec2 screen{(ndc.x * 0.5f + 0.5f) * viewport_size.x,
                               (1.0f - (ndc.y * 0.5f + 0.5f)) * viewport_size.y};
        if (screen.x < minimum.x || screen.x > maximum.x || screen.y < minimum.y ||
            screen.y > maximum.y) {
            return;
        }
        if (additive) {
            selection.add(handle);
        } else {
            selection.toggle(handle);
        }
    });
}

} // namespace ow::editor
