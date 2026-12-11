// FBX 形态键提取：把 ufbx blend shape 转换为引擎 MorphTarget。
// 设计：
//   - 输出顶点按 logical_vertices 映射回 ufbx 逻辑顶点，再查 blend shape 偏移
//   - 增量应用 world 方向变换（静态网格顶点已乘世界矩阵，骨骼网格传单位矩阵）
//   - 一个 blend channel 对应一个 MorphTarget：引擎是单形状线性叠加，
//     多 keyframe 通道取目标权重最高的形状，通道内插值不在支持范围
// 依赖：ufbx（vendored）。

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <ufbx.h>

#include "ow/gfx/mesh.hpp"

namespace ow::gfx::detail {

// logical_vertices[i] 是第 i 个输出顶点在 ufbx 网格里的逻辑顶点索引
// （即 model.vertices[] 的下标，通常取自 mesh->vertex_indices）。
[[nodiscard]] std::vector<MorphTarget> readFbxMorphTargets(
    const ufbx_mesh* mesh, std::span<const std::uint32_t> logical_vertices,
    const ufbx_matrix& world);

} // namespace ow::gfx::detail
