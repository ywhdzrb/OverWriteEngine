// 网格导航插件：从物理世界烘焙可行走格子，A* 寻路 + 视线平滑。
// 用途：NPC/角色寻路；不依赖 Scene 网格，按物理射线与胶囊净空判定。
// 限制：烘焙后的几何变化需要重新 build；支持 setBlocked 动态阻挡；格子级路径，无 NavMesh 多边形。

#pragma once

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>

namespace nav_grid {

struct NavGridDesc {
    glm::vec3 min_{-16.0f, -1.0f, -16.0f};
    glm::vec3 max_{16.0f, 4.0f, 16.0f};
    float cell_size_ = 0.5f;
    float agent_radius_ = 0.3f;
    float agent_height_ = 1.8f;
    float max_step_ = 0.5f;
    std::uint32_t max_nodes_ = 1U << 20U;  // 防御性上限
};

class NavGrid {
public:
    explicit NavGrid(NavGridDesc desc);

    // 从物理世界烘焙：向下射线找地面，双层球体检查净空。
    void build(ow::physics::World& world);

    // 世界坐标 → 最近可行走格子；没有则 false。
    bool findPath(const glm::vec3& start, const glm::vec3& end,
                  std::vector<glm::vec3>& out_path) const;

    // 动态阻挡：世界 XZ 矩形内的格子加/清阻挡标记，不重新烘焙。
    // blocked=false 只清除动态标记，不会把烘焙不可走的格子改成可走。
    void setBlocked(const glm::vec3& min, const glm::vec3& max, bool blocked) noexcept;

    [[nodiscard]] bool walkable(std::uint32_t x, std::uint32_t z) const noexcept;
    [[nodiscard]] const glm::vec3& cellCenter(std::uint32_t x, std::uint32_t z) const noexcept;
    [[nodiscard]] std::uint32_t width() const noexcept;
    [[nodiscard]] std::uint32_t depth() const noexcept;
    [[nodiscard]] std::size_t walkableCount() const noexcept;

private:
    struct Cell {
        float height_ = 0.0f;
        bool walkable_ = false;
        bool dynamic_blocked_ = false;
    };

    [[nodiscard]] bool cellWalkable(std::size_t index) const noexcept {
        return cells_[index].walkable_ && !cells_[index].dynamic_blocked_;
    }

    [[nodiscard]] bool cellCoords(const glm::vec3& world, int& x, int& z) const noexcept;
    [[nodiscard]] int nearestWalkable(int x, int z, int radius) const;
    [[nodiscard]] bool lineWalkable(const glm::vec3& from, const glm::vec3& to) const;
    void smoothPath(std::vector<glm::vec3>& path) const;

    NavGridDesc desc_{};
    std::uint32_t width_ = 0;
    std::uint32_t depth_ = 0;
    std::vector<Cell> cells_;
    std::vector<glm::vec3> centers_;
};

} // namespace nav_grid
