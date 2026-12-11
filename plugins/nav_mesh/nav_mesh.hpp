// 多边形导航网格插件：三角形单元 + 共享边邻接 + A* + 漏斗平滑。
// 用途：在不引入 Recast 的情况下提供多边形寻路；三角形图不需要格子对齐，
//       适用于任意三角化地面。
// 设计：
//   - 每个三角形是一个凸多边形单元，共享边（坐标量化匹配）自动建立邻接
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

class NavMesh {
public:
    // 添加或替换一个分块的三角形；退化三角形被跳过。全部退化返回 false。
    bool addChunk(std::uint32_t chunk_id, std::span<const Triangle> triangles);
    void removeChunk(std::uint32_t chunk_id);
    void clear();

    [[nodiscard]] std::size_t triangleCount() const noexcept { return cells_.size(); }
    [[nodiscard]] std::size_t chunkCount() const noexcept { return chunks_.size(); }

    // 寻路：start/end 必须位于网格内（允许在边上）。不可达或网格外返回空。
    [[nodiscard]] std::vector<glm::vec2> findPath(const glm::vec2& start,
                                                 const glm::vec2& end) const;
    [[nodiscard]] bool contains(const glm::vec2& point) const;
    // 最近三角形（用于网格外吸附）；无三角形返回 nullopt
    [[nodiscard]] std::optional<std::uint32_t> nearestTriangle(
        const glm::vec2& point) const;

private:
    struct Cell {
        Triangle triangle_;
        std::uint32_t chunk_ = 0;
        // 边 i：0 = a-b，1 = b-c，2 = c-a；-1 = 无邻接
        std::array<std::int32_t, 3> neighbors_{-1, -1, -1};
    };

    [[nodiscard]] std::optional<std::uint32_t> findTriangle(const glm::vec2& point) const;
    void rebuildAdjacency();
    [[nodiscard]] std::vector<std::uint32_t> findTrianglePath(
        std::uint32_t start, std::uint32_t goal) const;

    std::vector<Cell> cells_;
    std::vector<std::uint32_t> chunks_;  // 已注册分块 id
};

} // namespace nav_mesh
