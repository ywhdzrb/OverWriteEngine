// 渲染批处理逻辑实现：线性分组（组数少时比哈希更快且免分配）。

#include "ow/gfx/render_batch.hpp"

namespace ow::gfx {

void buildInstanceGroups(std::span<const InstanceKey> keys, std::size_t min_instances,
                         std::vector<InstanceGroup>& out) {
    out.clear();
    for (std::size_t i = 0; i < keys.size(); ++i) {
        bool found = false;
        for (InstanceGroup& group : out) {
            if (group.key_ == keys[i]) {
                group.items_.push_back(i);
                found = true;
                break;
            }
        }
        if (!found) {
            InstanceGroup group;
            group.key_ = keys[i];
            group.items_.push_back(i);
            out.push_back(std::move(group));
        }
    }

    // 过滤掉单实例组（保持顺序）
    std::size_t write = 0;
    for (std::size_t read = 0; read < out.size(); ++read) {
        if (out[read].items_.size() >= min_instances) {
            if (write != read) {
                out[write] = std::move(out[read]);
            }
            ++write;
        }
    }
    out.resize(write);
}

std::size_t selectLod(std::span<const float> max_distances, float distance) noexcept {
    if (max_distances.empty()) {
        return 0;
    }
    for (std::size_t i = 0; i < max_distances.size(); ++i) {
        if (distance <= max_distances[i]) {
            return i;
        }
    }
    return max_distances.size() - 1;
}

} // namespace ow::gfx
