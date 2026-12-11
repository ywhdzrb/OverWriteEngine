// 网格导航测试：烘焙可行走格子、A* 绕障、视线平滑、不可达返回 false。

#include <cmath>
#include <cstdio>
#include <vector>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>

#include "nav_grid.hpp"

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

bool inside(const glm::vec3& point, const glm::vec3& center, const glm::vec3& half) {
    return std::abs(point.x - center.x) <= half.x + 1e-4f &&
           std::abs(point.z - center.z) <= half.z + 1e-4f;
}

} // namespace

int main() {
    using namespace ow;

    physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = true;
    world_desc.job_threads_ = 0;
    physics::World world(world_desc);

    // 中间障碍墙：x=0，z∈[-1.5,1.5]，高 2m
    physics::BodyDesc wall{};
    wall.shape_.type_ = physics::ShapeType::Box;
    wall.shape_.half_extent_ = {0.25f, 1.0f, 1.5f};
    wall.position_ = {0.0f, 1.0f, 0.0f};
    wall.dynamic_ = false;
    const auto wall_body = world.createBody(wall);
    check(wall_body.valid(), "静态障碍墙已创建");

    nav_grid::NavGridDesc desc{};
    desc.min_ = {-4.0f, -1.0f, -4.0f};
    desc.max_ = {4.0f, 3.0f, 4.0f};
    desc.cell_size_ = 0.5f;
    desc.agent_radius_ = 0.3f;
    desc.agent_height_ = 1.8f;
    nav_grid::NavGrid grid(desc);
    check(grid.width() > 0 && grid.depth() > 0, "导航网格尺寸有效");
    grid.build(world);
    std::printf("[INFO] 可行走格子 %zu/%u\n", grid.walkableCount(),
                grid.width() * grid.depth());
    check(grid.walkableCount() > 100, "地面大部分可行走");
    check(!grid.walkable(8, 8), "障碍中心不可行走");

    std::vector<glm::vec3> path;
    const bool found = grid.findPath({-2.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, path);
    check(found, "绕过障碍找到路径");
    check(path.size() >= 2, "路径包含多个航点");
    bool avoids_wall = true;
    float max_abs_z = 0.0f;
    for (const glm::vec3& point : path) {
        if (inside(point, {0.0f, 0.0f, 0.0f}, {0.5f, 0.0f, 1.6f})) {
            avoids_wall = false;
        }
        max_abs_z = std::max(max_abs_z, std::abs(point.z));
    }
    std::printf("[INFO] 路径航点 %zu，绕行 |z| 最大 %.2f\n", path.size(), max_abs_z);
    check(avoids_wall, "路径避开障碍网格");
    check(max_abs_z > 1.2f, "路径从障碍侧面绕行");
    check(std::abs(path.front().x + 2.0f) < 1e-3f &&
              std::abs(path.back().x - 2.0f) < 1e-3f,
          "路径端点保持世界坐标");

    path.clear();
    check(!grid.findPath({-100.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, path),
          "起点在网格外返回 false");

    // 动态阻挡：z=2 的直线被挡住后绕行，清除后恢复可走
    std::vector<glm::vec3> direct;
    check(grid.findPath({-2.0f, 0.0f, 2.0f}, {2.0f, 0.0f, 2.0f}, direct),
          "动态阻挡前直线路径存在");
    check(grid.walkable(8, 12), "动态阻挡前中心格可走");
    grid.setBlocked({-0.5f, -1.0f, 1.5f}, {0.5f, 3.0f, 2.5f}, true);
    check(!grid.walkable(8, 12), "动态阻挡后中心格不可走");
    std::vector<glm::vec3> detour;
    const bool detour_found =
        grid.findPath({-2.0f, 0.0f, 2.0f}, {2.0f, 0.0f, 2.0f}, detour);
    check(detour_found, "动态阻挡后仍可绕行");
    bool avoids_dynamic = true;
    for (const glm::vec3& point : detour) {
        if (inside(point, {0.0f, 0.0f, 2.0f}, {0.5f, 0.0f, 0.5f})) {
            avoids_dynamic = false;
        }
    }
    check(avoids_dynamic, "路径避开动态阻挡区域");
    grid.setBlocked({-0.5f, -1.0f, 1.5f}, {0.5f, 3.0f, 2.5f}, false);
    check(grid.walkable(8, 12), "清除动态阻挡后恢复可走");

    if (g_failures == 0) {
        std::printf("[OK] 网格导航：烘焙/A*/绕障/平滑\n");
        return 0;
    }
    return 1;
}
