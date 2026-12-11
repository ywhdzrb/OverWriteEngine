// 多边形导航网格插件：三角形输入 + Hertel-Mehlhorn 凸多边形合并 + 共享边邻接
// + A* + 漏斗平滑。合并后对邻接边做 T-junction 顶点对齐。
// 用途：在不引入 Recast 的情况下提供多边形寻路；合并后单元数少于三角形数，
//       适用于任意三角化地面。
// 设计：
//   - 每个单元是 CCW 凸多边形（由相邻三角形合并而成，Hertel-Mehlhorn 贪心）
//   - addChunk/removeChunk 支持流式分块；跨块共享边同样自动连接/断开
//   - findPath 返回漏斗平滑后的路径点（含起终点）；不可达返回空
//   - 2D（XZ 平面），高度/坡度过滤由调用方在构建前完成
// 线程安全：构建与查询限单线程。

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace nav_mesh {

struct Triangle {
    glm::vec2 a_{0.0f};
    glm::vec2 b_{0.0f};
    glm::vec2 c_{0.0f};
};

struct Triangle3D {
    glm::vec3 a_{0.0f};
    glm::vec3 b_{0.0f};
    glm::vec3 c_{0.0f};
};

// 可走面过滤：坡度（法线与竖直方向夹角）+ 高度范围；高度取三角形三个顶点，
// 任一顶点越界即剔除（保守，避免跨台阶段）
struct WalkableOptions {
    float max_slope_degrees_ = 45.0f;
    float min_height_ = -1e30f;
    float max_height_ = 1e30f;
};

// 把 3D 三角形投影到 XZ 并过滤坡度/高度；退化三角形跳过
[[nodiscard]] std::vector<Triangle> walkableTriangles(
    std::span<const Triangle3D> triangles, const WalkableOptions& options = {});

// 从索引网格（每 3 个索引一个三角形）提取可走 2D 三角形
[[nodiscard]] std::vector<Triangle> walkableTrianglesFromMesh(
    std::span<const glm::vec3> vertices, std::span<const std::uint32_t> indices,
    const WalkableOptions& options = {});

class NavMesh {
public:
    // 添加或替换一个分块的三角形；退化三角形被跳过，随后做凸多边形合并。
    // 全部退化返回 false。
    bool addChunk(std::uint32_t chunk_id, std::span<const Triangle> triangles);
    void removeChunk(std::uint32_t chunk_id);
    void clear();

    // 合并后的凸多边形单元数
    [[nodiscard]] std::size_t polygonCount() const noexcept { return cells_.size(); }
    [[nodiscard]] std::size_t chunkCount() const noexcept { return chunks_.size(); }

    // 寻路：start/end 必须位于网格内（允许在边上）。不可达或网格外返回空。
    [[nodiscard]] std::vector<glm::vec2> findPath(const glm::vec2& start,
                                                 const glm::vec2& end) const;
    [[nodiscard]] bool contains(const glm::vec2& point) const;
    // 最近多边形（用于网格外吸附）；无单元返回 nullopt
    [[nodiscard]] std::optional<std::uint32_t> nearestTriangle(
        const glm::vec2& point) const;

private:
    struct Cell {
        std::vector<glm::vec2> vertices_;  // CCW 凸多边形
        std::uint32_t chunk_ = 0;
        // 边 i：vertices_[i] -> vertices_[(i+1)%n]；-1 = 无邻接
        std::vector<std::int32_t> neighbors_;
    };

    [[nodiscard]] std::optional<std::uint32_t> findTriangle(const glm::vec2& point) const;
    void rebuildAdjacency();
    // 一轮贪心合并（Hertel-Mehlhorn）：合并共享边两侧的凸多边形
    bool mergePass();
    // 合并后对齐 T-junction：把落在边内部的邻接顶点插入边，保证邻接匹配
    void alignTJunctions();
    // 移除共线顶点（T-junction 对顶点），合并前清理旧分块
    void stripCollinear();
    [[nodiscard]] std::vector<std::uint32_t> findTrianglePath(
        std::uint32_t start, std::uint32_t goal) const;

    std::vector<Cell> cells_;
    std::vector<std::uint32_t> chunks_;  // 已注册分块 id
};

} // namespace nav_mesh
