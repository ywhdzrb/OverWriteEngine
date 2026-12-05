// 渲染批处理逻辑：实例化分组与 LOD 选择（纯 CPU，可单测）。
// 职责：为 Renderer 提供与图形 API 无关的分组/选择决策。
// 约定：
//   - 实例化只对共享网格+材质的不透明实体生效，组内索引指向输入数组
//   - LOD 阈值严格递增，返回"第一个够近的级别"，全超出取最后一级

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ow::gfx {

// 实例化分组键：网格与材质对象地址（同一对象才可合并批次）
struct InstanceKey {
    std::uintptr_t mesh_ = 0;
    std::uintptr_t material_ = 0;
    // 非 0 时强制唯一：LOD 过渡实例共享 push constant 无法逐实例 dither，
    // 用唯一 tag 使它们无法合批、回退到逐物体绘制
    std::uintptr_t tag_ = 0;

    [[nodiscard]] bool operator==(const InstanceKey& other) const noexcept {
        return mesh_ == other.mesh_ && material_ == other.material_ && tag_ == other.tag_;
    }
};

struct InstanceGroup {
    InstanceKey key_{};
    std::vector<std::size_t> items_;  // 输入数组下标（升序）
    std::size_t start_ = 0;           // 渲染器填充：实例数据在批次缓冲中的起始下标
};

// 按 key 分组，只输出成员数 >= min_instances 的组（其余留给单实例路径）。
// 组顺序按 key 首次出现顺序；out 会被清空后复用。
void buildInstanceGroups(std::span<const InstanceKey> keys, std::size_t min_instances,
                         std::vector<InstanceGroup>& out);

// LOD 选择：返回第一个 distance <= max_distances[i] 的索引；
// 全超出返回最后一级索引；空列表返回 0。
[[nodiscard]] std::size_t selectLod(std::span<const float> max_distances,
                                    float distance) noexcept;

} // namespace ow::gfx
