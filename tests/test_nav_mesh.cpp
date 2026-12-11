// 多边形导航网格测试：三角形邻接、A*、漏斗平滑、不可达与分块流式。

#include "nav_mesh.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

std::array<nav_mesh::Triangle, 2> quad(float x, float y, float size) {
    const glm::vec2 a{x, y};
    const glm::vec2 b{x + size, y};
    const glm::vec2 c{x + size, y + size};
    const glm::vec2 d{x, y + size};
    return {nav_mesh::Triangle{a, b, c}, nav_mesh::Triangle{a, c, d}};
}

std::vector<nav_mesh::Triangle> grid(float cell, int nx, int ny,
                                     std::optional<std::pair<int, int>> skip = {}) {
    std::vector<nav_mesh::Triangle> triangles;
    for (int y = 0; y < ny; ++y) {
        for (int x = 0; x < nx; ++x) {
            if (skip.has_value() && skip->first == x && skip->second == y) {
                continue;
            }
            const auto [first, second] =
                quad(static_cast<float>(x) * cell, static_cast<float>(y) * cell, cell);
            triangles.push_back(first);
            triangles.push_back(second);
        }
    }
    return triangles;
}

float pathLength(const std::vector<glm::vec2>& path) {
    float length = 0.0f;
    for (std::size_t i = 1; i < path.size(); ++i) {
        length += glm::length(path[i] - path[i - 1]);
    }
    return length;
}

} // namespace

int main() {
    using namespace nav_mesh;

    // 直线路径：3x3 网格不跳块
    {
        NavMesh mesh;
        const std::vector<Triangle> triangles = grid(3.0f, 3, 3);
        check(mesh.addChunk(1, triangles), "构建 3x3 网格");
        check(mesh.polygonCount() < 18, "凸多边形合并减少单元数");
        check(mesh.chunkCount() == 1, "分块计数");
        std::printf("[INFO] 3x3 网格：18 三角形合并为 %zu 个凸多边形\n",
                    mesh.polygonCount());
        check(mesh.contains({4.5f, 4.5f}), "网格内点");
        check(!mesh.contains({-1.0f, 4.5f}), "网格外点");
        const std::vector<glm::vec2> path = mesh.findPath({0.5f, 0.5f}, {8.5f, 8.5f});
        check(!path.empty(), "直线路径存在");
        if (!path.empty()) {
            check(glm::length(path.front() - glm::vec2{0.5f, 0.5f}) < 1e-4f,
                  "路径保留起点");
            check(glm::length(path.back() - glm::vec2{8.5f, 8.5f}) < 1e-4f,
                  "路径保留终点");
            check(pathLength(path) < 12.0f, "直线路径接近直线距离");
            std::printf("[INFO] 直线路径点数=%zu 长度=%.2f\n", path.size(),
                        pathLength(path));
        }
    }

    // 中心障碍：路径必须绕行
    {
        NavMesh mesh;
        const std::vector<Triangle> triangles = grid(3.0f, 3, 3, std::pair{1, 1});
        check(mesh.addChunk(1, triangles), "构建带中心障碍的网格");
        const std::vector<glm::vec2> path = mesh.findPath({1.5f, 4.5f}, {7.5f, 4.5f});
        check(!path.empty(), "绕行路径存在");
        if (!path.empty()) {
            std::printf("[INFO] 绕行路径点数=%zu 长度=%.2f\n", path.size(),
                        pathLength(path));
            check(path.size() >= 3, "绕行路径有拐点");
            check(pathLength(path) > 6.5f, "绕行路径长于直线");
        }
        // 起点在障碍内：网格外
        check(mesh.findPath({4.5f, 4.5f}, {7.5f, 7.5f}).empty(), "起点在障碍内返回空");
    }

    // 不可达区域
    {
        NavMesh mesh;
        const auto left = quad(0.0f, 0.0f, 4.0f);
        const auto right = quad(10.0f, 0.0f, 4.0f);
        mesh.addChunk(1, std::span<const Triangle>(left));
        mesh.addChunk(2, std::span<const Triangle>(right));
        check(mesh.findPath({1.0f, 1.0f}, {11.0f, 1.0f}).empty(), "分离区域不可达");
    }

    // 分块流式：跨块共享边连接/断开
    {
        NavMesh mesh;
        // 左列（x 0..4.5，y 0..9）与右列（x 4.5..9）
        std::vector<Triangle> left;
        std::vector<Triangle> right;
        for (int y = 0; y < 3; ++y) {
            const float y0 = static_cast<float>(y) * 3.0f;
            const auto left_quad = quad(0.0f, y0, 3.0f);
            left.insert(left.end(), left_quad.begin(), left_quad.end());
            const auto right_quad = quad(3.0f, y0, 3.0f);
            right.insert(right.end(), right_quad.begin(), right_quad.end());
        }
        check(mesh.addChunk(1, left), "加载左分块");
        check(mesh.findPath({1.0f, 1.0f}, {5.0f, 1.0f}).empty(),
              "右分块缺失时跨块路径为空");
        check(!mesh.findPath({1.0f, 1.0f}, {1.0f, 8.0f}).empty(), "左分块内部可达");
        check(mesh.addChunk(2, right), "加载右分块");
        check(!mesh.findPath({1.0f, 1.0f}, {5.0f, 1.0f}).empty(), "加载后可跨块寻路");
        mesh.removeChunk(2);
        check(mesh.findPath({1.0f, 1.0f}, {5.0f, 1.0f}).empty(), "卸载后跨块路径断开");
        check(mesh.chunkCount() == 1, "卸载后分块计数");
        mesh.clear();
        check(mesh.polygonCount() == 0 && mesh.chunkCount() == 0, "clear 清空");
    }

    // 凸多边形合并：单个方块（两个三角形）合并为一个四边形
    {
        NavMesh mesh;
        check(mesh.addChunk(1, grid(3.0f, 1, 1)), "构建单个方块");
        check(mesh.polygonCount() == 1, "两个三角形合并为一个凸多边形");
        // L 形（三个方块）：凹角阻止合并成单一单元
        std::vector<Triangle> l_shape;
        const std::array<std::pair<float, float>, 3> cells = {
            std::pair{0.0f, 0.0f}, std::pair{3.0f, 0.0f}, std::pair{0.0f, 3.0f}};
        for (const auto& [x, y] : cells) {
            const auto [first, second] = quad(x, y, 3.0f);
            l_shape.push_back(first);
            l_shape.push_back(second);
        }
        NavMesh l_mesh;
        check(l_mesh.addChunk(1, l_shape), "构建 L 形网格");
        std::printf("[INFO] L 形：6 三角形合并为 %zu 个凸多边形\n",
                    l_mesh.polygonCount());
        check(l_mesh.polygonCount() >= 2, "L 形凹角不合并为单一单元");
        check(!l_mesh.findPath({1.0f, 1.0f}, {4.0f, 1.0f}).empty(),
              "L 形内部寻路");
    }

    // 坡度/高度过滤：水平/30° 可走，60°/高台/低洼剔除
    {
        std::vector<Triangle3D> triangles;
        const auto slope = [](float degrees) {
            const float rise = std::tan(glm::radians(degrees));
            return Triangle3D{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f},
                              {0.0f, rise, 1.0f}};
        };
        triangles.push_back({{0.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f},
                             {0.0f, 0.0f, 3.0f}});  // 水平
        triangles.push_back(slope(30.0f));
        triangles.push_back(slope(60.0f));
        triangles.push_back({{0.0f, 10.0f, 0.0f}, {3.0f, 10.0f, 0.0f},
                             {0.0f, 10.0f, 3.0f}});  // 高台
        triangles.push_back({{0.0f, -5.0f, 0.0f}, {3.0f, -5.0f, 0.0f},
                             {0.0f, -5.0f, 3.0f}});  // 低洼
        WalkableOptions options;
        options.max_slope_degrees_ = 45.0f;
        options.min_height_ = -1.0f;
        options.max_height_ = 5.0f;
        const std::vector<Triangle> walkable = walkableTriangles(triangles, options);
        check(walkable.size() == 2, "坡度/高度过滤保留水平与 30° 面");
        if (!walkable.empty()) {
            check(std::abs(walkable[0].a_.x) < 1e-5f &&
                      std::abs(walkable[0].a_.y) < 1e-5f,
                  "3D 投影到 XZ 平面");
        }

        const std::vector<glm::vec3> vertices = {
            {0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f}};
        const std::vector<std::uint32_t> indices = {0, 1, 2};
        const std::vector<Triangle> from_mesh =
            walkableTrianglesFromMesh(vertices, indices, options);
        check(from_mesh.size() == 1, "索引网格提取可走三角形");
        const std::vector<std::uint32_t> bad_indices = {0, 1, 99};
        check(walkableTrianglesFromMesh(vertices, bad_indices, options).empty(),
              "越界索引跳过");
    }

    // 最近三角形与退化输入
    {
        NavMesh mesh;
        const auto triangles = quad(0.0f, 0.0f, 4.0f);
        check(mesh.addChunk(7, std::span<const Triangle>(triangles)), "构建单个方块");
        const std::optional<std::uint32_t> nearest = mesh.nearestTriangle({-1.0f, 2.0f});
        check(nearest.has_value(), "网格外吸附到最近三角形");
        const Triangle degenerate{{0.0f, 0.0f}, {1.0f, 0.0f}, {2.0f, 0.0f}};
        NavMesh empty_mesh;
        check(!empty_mesh.addChunk(1, std::span<const Triangle>(&degenerate, 1)),
              "全退化三角形拒绝");
        check(empty_mesh.polygonCount() == 0, "拒绝后没有单元");
    }

    if (g_failures == 0) {
        std::printf("[OK] 多边形导航网格全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
