// 多选集合：单选 / Ctrl 切换 / 主选中回退 / 失效句柄清理。
// 主选中 = 最后一次选中的成员（gizmo 与属性面板只作用于主选中；
// 批量变换/删除作用于全部成员），移出主选中时回退到剩余最后一项。
// 线程安全：无。主线程使用。

#pragma once

#include <functional>
#include <optional>
#include <vector>

#include "ow/life.hpp"
#include "ow/scene/scene.hpp"

namespace ow::editor {

class Selection {
public:
    // 单选：清空后只保留 handle
    void select(life::Handle<scene::Entity> handle);

    // 切换成员：不存在则加入并设为主选中；存在则移出（主选中随之回退）
    void toggle(life::Handle<scene::Entity> handle);

    // 清空全部
    void clear() noexcept;

    [[nodiscard]] bool contains(life::Handle<scene::Entity> handle) const noexcept;
    [[nodiscard]] bool empty() const noexcept { return items_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return items_.size(); }

    [[nodiscard]] const std::vector<life::Handle<scene::Entity>>& items() const noexcept {
        return items_;
    }

    // 主选中（属性面板/gizmo 显示）；空集合返回 nullopt
    [[nodiscard]] std::optional<life::Handle<scene::Entity>> primary() const noexcept {
        return primary_;
    }

    // 按存活判断清理失效句柄；主选中失效时回退到剩余最后一项
    void prune(const std::function<bool(life::Handle<scene::Entity>)>& alive);

private:
    std::vector<life::Handle<scene::Entity>> items_;
    std::optional<life::Handle<scene::Entity>> primary_;
};

} // namespace ow::editor
