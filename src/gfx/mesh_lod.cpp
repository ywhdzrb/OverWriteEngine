// 自动 LOD 生成：quadric 边折叠减面（meshoptimizer 后端）。
// 关键设计：
//   - 法线/UV 作为顶点属性参与误差度量，保留贴图接缝与硬边
//   - 边界锁定避免开放网格（叶片、布料）被收缩出洞
//   - 逐级简化（LOD N 以上一级为输入），百万级网格无需每级全量重算

#include "ow/gfx/mesh_lod.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <unordered_set>

namespace ow::gfx {
namespace {

constexpr std::uint32_t kInvalidIndex = std::numeric_limits<std::uint32_t>::max();

// 从简化的索引缓冲紧凑化顶点：丢弃未被引用的源顶点，建立旧索引到新索引的映射。
MeshData compactVertices(const MeshData& source, const std::vector<std::uint32_t>& indices) {
    MeshData result;
    result.indices_.reserve(indices.size());
    std::vector<std::uint32_t> remap(source.vertices_.size(), kInvalidIndex);
    for (const std::uint32_t index : indices) {
        if (index >= source.vertices_.size()) {
            continue;  // 后端返回越界索引属于库内部错误，跳过该索引保持结果可控
        }
        std::uint32_t& mapped = remap[index];
        if (mapped == kInvalidIndex) {
            mapped = static_cast<std::uint32_t>(result.vertices_.size());
            result.vertices_.push_back(source.vertices_[index]);
        }
        result.indices_.push_back(mapped);
    }
    // 丢弃紧凑化时跳过的索引可能留下的非三角形尾巴
    result.indices_.resize(result.indices_.size() / 3 * 3);
    return result;
}

// 并查集：按共享顶点找独立网格块（叶片卡片通常是独立 island）
class DisjointSet {
public:
    explicit DisjointSet(std::size_t count) : parent_(count), rank_(count, 0) {
        for (std::size_t i = 0; i < count; ++i) {
            parent_[i] = static_cast<std::uint32_t>(i);
        }
    }
    std::uint32_t find(std::uint32_t index) {
        while (parent_[index] != index) {
            parent_[index] = parent_[parent_[index]];
            index = parent_[index];
        }
        return index;
    }
    void unite(std::uint32_t a, std::uint32_t b) {
        a = find(a);
        b = find(b);
        if (a == b) {
            return;
        }
        if (rank_[a] < rank_[b]) {
            std::swap(a, b);
        }
        parent_[b] = a;
        if (rank_[a] == rank_[b]) {
            ++rank_[a];
        }
    }

private:
    std::vector<std::uint32_t> parent_;
    std::vector<std::uint8_t> rank_;
};

// alpha 卡片：按 island 面积从小到大整块丢弃小叶片，直到接近目标三角形数。
// 保留占三角形总数 1/4 以上的大 island（树干/枝干），避免把主体删掉。
void dropSmallIslands(MeshData& mesh, std::size_t target_triangles) {
    const std::size_t source_triangles = mesh.indices_.size() / 3;
    if (source_triangles == 0 || target_triangles >= source_triangles) {
        return;
    }
    DisjointSet sets(mesh.vertices_.size());
    for (std::size_t i = 0; i + 2 < mesh.indices_.size(); i += 3) {
        const std::uint32_t a = mesh.indices_[i];
        const std::uint32_t b = mesh.indices_[i + 1];
        const std::uint32_t c = mesh.indices_[i + 2];
        sets.unite(a, b);
        sets.unite(b, c);
    }

    struct Island {
        double area_ = 0.0;
        std::size_t triangles_ = 0;
    };
    std::vector<Island> islands(mesh.vertices_.size());
    for (std::size_t i = 0; i + 2 < mesh.indices_.size(); i += 3) {
        const std::uint32_t a = mesh.indices_[i];
        const std::uint32_t b = mesh.indices_[i + 1];
        const std::uint32_t c = mesh.indices_[i + 2];
        const glm::vec3 edge1 = mesh.vertices_[b].position_ - mesh.vertices_[a].position_;
        const glm::vec3 edge2 = mesh.vertices_[c].position_ - mesh.vertices_[a].position_;
        Island& island = islands[sets.find(a)];
        island.area_ += 0.5 * static_cast<double>(glm::length(glm::cross(edge1, edge2)));
        ++island.triangles_;
    }

    std::vector<std::uint32_t> order;
    order.reserve(mesh.vertices_.size());
    for (std::uint32_t i = 0; i < islands.size(); ++i) {
        if (islands[i].triangles_ > 0) {
            order.push_back(i);
        }
    }
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
        return islands[a].area_ < islands[b].area_;
    });

    std::vector<std::uint32_t> island_of_triangle(source_triangles, 0);
    for (std::size_t i = 0; i + 2 < mesh.indices_.size(); i += 3) {
        island_of_triangle[i / 3] = sets.find(mesh.indices_[i]);
    }
    std::size_t remaining = source_triangles;
    const std::size_t target_with_slack =
        target_triangles + std::max<std::size_t>(target_triangles / 4, 1);
    std::unordered_set<std::uint32_t> dropped;
    for (const std::uint32_t root : order) {
        if (remaining <= target_with_slack) {
            break;
        }
        const Island& island = islands[root];
        if (island.triangles_ > source_triangles / 4) {
            continue;  // 大块主体不整块丢弃
        }
        dropped.insert(root);
        remaining -= island.triangles_;
    }
    if (dropped.empty()) {
        return;
    }
    std::vector<std::uint32_t> filtered;
    filtered.reserve(remaining * 3);
    for (std::size_t tri = 0; tri < source_triangles; ++tri) {
        if (dropped.count(island_of_triangle[tri]) != 0) {
            continue;
        }
        filtered.push_back(mesh.indices_[tri * 3]);
        filtered.push_back(mesh.indices_[tri * 3 + 1]);
        filtered.push_back(mesh.indices_[tri * 3 + 2]);
    }
    mesh.indices_ = std::move(filtered);
}

// 对一级网格执行减面；成功时写入 level 并返回 true。
bool simplifyOnce(const MeshData& source, std::size_t target_triangles,
                  std::size_t source_triangles, const MeshLodOptions& options,
                  MeshLodLevel& level) {
    if (source.vertices_.empty() || source.indices_.size() < 3 ||
        source.indices_.size() % 3 != 0 || target_triangles == 0) {
        return false;
    }

    static_assert(std::is_standard_layout_v<Vertex>);
    static_assert(offsetof(Vertex, position_) == 0);
    static_assert(offsetof(Vertex, normal_) == sizeof(glm::vec3));
    static_assert(offsetof(Vertex, uv_) == sizeof(glm::vec3) * 2);

    // 属性布局与 Vertex 一致：法线 xyz + UV xy 连续存放
    const float attribute_weights[5] = {
        options.normal_weight_, options.normal_weight_, options.normal_weight_,
        options.uv_weight_, options.uv_weight_,
    };
    constexpr std::size_t kAttributeCount = 5;

    std::vector<std::uint32_t> simplified(source.indices_.size());
    const std::size_t target_index_count =
        std::min(target_triangles * 3, source.indices_.size());
    unsigned int flags = 0;
    if (options.lock_border_) {
        flags |= meshopt_SimplifyLockBorder;
    }

    float result_error = 0.0f;
    const std::size_t result_index_count = meshopt_simplifyWithAttributes(
        simplified.data(), source.indices_.data(), source.indices_.size(),
        &source.vertices_[0].position_.x, source.vertices_.size(), sizeof(Vertex),
        &source.vertices_[0].normal_.x, sizeof(Vertex), attribute_weights, kAttributeCount,
        nullptr, target_index_count, std::max(options.target_error_, 0.0f), flags,
        &result_error);
    if (result_index_count < 3 || result_index_count >= source.indices_.size()) {
        return false;
    }
    simplified.resize(result_index_count);

    MeshData compacted = compactVertices(source, simplified);
    if (compacted.indices_.size() < 3 || compacted.indices_.size() >= source.indices_.size()) {
        return false;
    }

    level.geometry_ = std::move(compacted);
    level.ratio_ = source_triangles != 0
                       ? static_cast<float>(level.geometry_.indices_.size() / 3) /
                             static_cast<float>(source_triangles)
                       : 0.0f;
    level.error_ = result_error;
    return true;
}

} // namespace

MeshLodChain generateMeshLods(const MeshData& source, const MeshLodOptions& options) {
    MeshLodChain chain;
    if (source.vertices_.empty() || source.indices_.empty() ||
        source.indices_.size() % 3 != 0) {
        return chain;
    }
    chain.source_triangles_ = source.indices_.size() / 3;
    if (chain.source_triangles_ <= options.min_triangles_) {
        return chain;
    }

    const MeshData* current = &source;
    std::size_t current_triangles = chain.source_triangles_;

    for (const float ratio : options.ratios_) {
        if (!(ratio > 0.0f) || ratio >= 1.0f) {
            continue;
        }
        // 目标按源网格计算，保证 LOD 比例不会因逐级误差累积而漂移
        std::size_t target_triangles = static_cast<std::size_t>(
            std::llround(static_cast<double>(chain.source_triangles_) * ratio));
        target_triangles = std::max(target_triangles, options.min_triangles_);
        if (target_triangles >= current_triangles) {
            continue;
        }
        // alpha 卡片模式：先把小叶片整块丢弃，再对剩余网格做 QEM
        std::optional<MeshData> card_reduced;
        const MeshData* input = current;
        if (options.alpha_card_mode_) {
            card_reduced = *current;
            dropSmallIslands(*card_reduced, target_triangles);
            if (card_reduced->indices_.size() < current->indices_.size()) {
                input = &*card_reduced;
            }
        }

        MeshLodLevel level;
        if (!simplifyOnce(*input, target_triangles, chain.source_triangles_, options, level)) {
            if (card_reduced.has_value() && input == &*card_reduced &&
                !card_reduced->indices_.empty()) {
                // 卡片丢弃已经达到目标，meshopt 不再减面：直接作为一级
                level.geometry_ = std::move(*card_reduced);
                level.ratio_ = static_cast<float>(level.geometry_.indices_.size() / 3) /
                               static_cast<float>(chain.source_triangles_);
                level.error_ = 0.0f;
            } else {
                continue;
            }
        }
        chain.levels_.push_back(std::move(level));
        current = &chain.levels_.back().geometry_;
        current_triangles = current->indices_.size() / 3;
        if (current_triangles <= options.min_triangles_) {
            break;
        }
    }
    return chain;
}

} // namespace ow::gfx
