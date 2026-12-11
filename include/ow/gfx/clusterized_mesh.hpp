// 虚拟几何（cluster 层级）阶段 1：网格按固定三角形数拆分为 cluster。
// 职责：
//   - 为每个 cluster 记录原索引缓冲中的区间（共享顶点/索引缓冲，不重排数据）
//   - 计算 cluster 局部空间包围球，供渲染器逐 cluster 视锥剔除
// 设计限制：阶段 1 只做 CPU 视锥剔除 + 间接绘制；遮挡剔除与软件光栅化后续阶段。
// 依赖：gfx::Vertex（网格顶点格式）。
// 线程安全：纯函数，无状态。

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"

namespace ow::gfx {

// 一个 cluster：原索引缓冲的连续区间 + 局部包围球 + 可选的简化 LOD 索引区间。
// LOD 索引由 buildMeshClusters 追加到调用方提供的 lod_indices 数组（全局顶点
// 索引），渲染器按距离切换到该区间（index_count 约为原簇一半）。
struct MeshCluster {
    std::uint32_t first_index_ = 0;
    std::uint32_t index_count_ = 0;
    glm::vec3 bounds_center_{0.0f};
    float bounds_radius_ = 0.0f;
    std::uint32_t lod_first_index_ = 0;
    std::uint32_t lod_index_count_ = 0;  // 0 = 没有简化版本（简化失败/未请求）
};

// 按三角形数量切分 cluster（max_triangles_per_cluster >= 1）。
// 每个 cluster 的包围球由区间内实际引用的顶点计算（较紧的剔除球）。
// lod_indices 非空时为每个簇用 meshoptimizer 生成 target_ratio 比例的简化索引
// （全局顶点索引）追加到该数组，并填充 lod_first_index_/lod_index_count_；
// 简化失败或未变小则 lod_index_count_ 保持 0。
// 顶点索引越界或索引数不是 3 的倍数时抛 std::invalid_argument。
[[nodiscard]] std::vector<MeshCluster> buildMeshClusters(
    std::span<const Vertex> vertices, std::span<const std::uint32_t> indices,
    std::uint32_t max_triangles_per_cluster = 64,
    std::vector<std::uint32_t>* lod_indices = nullptr, float lod_ratio = 0.5f);

} // namespace ow::gfx
