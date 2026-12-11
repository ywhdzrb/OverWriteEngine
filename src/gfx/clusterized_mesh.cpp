// cluster 构建实现：按三角形分批，用区间内顶点的包围盒 + 最大距离生成包围球。
// 包围球略保守（以包围盒中心为球心），保证视锥剔除不误剔。

#include "ow/gfx/clusterized_mesh.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>

#include <meshoptimizer.h>

namespace ow::gfx {

std::vector<MeshCluster> buildMeshClusters(std::span<const Vertex> vertices,
                                           std::span<const std::uint32_t> indices,
                                           std::uint32_t max_triangles_per_cluster,
                                           std::vector<std::uint32_t>* lod_indices,
                                           float lod_ratio) {
    if (max_triangles_per_cluster == 0) {
        throw std::invalid_argument("cluster 至少包含 1 个三角形");
    }
    if (indices.size() % 3 != 0) {
        throw std::invalid_argument("索引数量必须是 3 的倍数");
    }
    for (const std::uint32_t index : indices) {
        if (index >= vertices.size()) {
            throw std::invalid_argument("索引越界：" + std::to_string(index));
        }
    }

    const std::size_t cluster_index_count =
        static_cast<std::size_t>(max_triangles_per_cluster) * 3;
    std::vector<MeshCluster> clusters;
    clusters.reserve((indices.size() + cluster_index_count - 1) / cluster_index_count);

    for (std::size_t start = 0; start < indices.size(); start += cluster_index_count) {
        const std::size_t count = std::min(cluster_index_count, indices.size() - start);

        // 区间内引用顶点的包围盒（局部空间）
        glm::vec3 min(std::numeric_limits<float>::max());
        glm::vec3 max(std::numeric_limits<float>::lowest());
        for (std::size_t i = start; i < start + count; ++i) {
            const glm::vec3& position = vertices[indices[i]].position_;
            min = glm::min(min, position);
            max = glm::max(max, position);
        }
        const glm::vec3 center = (min + max) * 0.5f;
        float radius = 0.0f;
        for (std::size_t i = start; i < start + count; ++i) {
            radius = std::max(radius, glm::length(vertices[indices[i]].position_ - center));
        }

        MeshCluster cluster{static_cast<std::uint32_t>(start),
                            static_cast<std::uint32_t>(count), center, radius, 0, 0};
        // cluster LOD：meshoptimizer 简化到原三角形数的 lod_ratio（至少 1 个三角）
        if (lod_indices != nullptr && count >= 6) {
            const float ratio = std::clamp(lod_ratio, 0.05f, 0.95f);
            const std::size_t target = std::max<std::size_t>(
                3, static_cast<std::size_t>(count / 3 * ratio) * 3);
            std::vector<std::uint32_t> simplified(count);
            const std::size_t result = meshopt_simplify(
                simplified.data(), indices.data() + start, count,
                &vertices[0].position_.x, vertices.size(), sizeof(Vertex), target,
                /*target_error=*/0.05f, /*options=*/0);
            if (result >= 3 && result < count) {
                cluster.lod_first_index_ =
                    static_cast<std::uint32_t>(lod_indices->size());
                cluster.lod_index_count_ = static_cast<std::uint32_t>(result);
                lod_indices->insert(lod_indices->end(), simplified.begin(),
                                    simplified.begin() + static_cast<std::ptrdiff_t>(result));
            }
        }
        clusters.push_back(cluster);
    }
    return clusters;
}

} // namespace ow::gfx
