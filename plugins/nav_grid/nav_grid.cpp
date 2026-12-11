// 网格导航插件实现：射线地面高度 + A* + 视线平滑。

#include "nav_grid.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <queue>
#include <vector>

#include <ow/plugin/plugin.hpp>

namespace nav_grid {
namespace {

constexpr float kInfinity = std::numeric_limits<float>::max();

} // namespace

NavGrid::NavGrid(NavGridDesc desc) : desc_(desc) {
    desc_.cell_size_ = std::max(desc_.cell_size_, 0.05f);
    desc_.agent_radius_ = std::max(desc_.agent_radius_, 0.01f);
    desc_.agent_height_ = std::max(desc_.agent_height_, desc_.agent_radius_ * 2.0f);
    desc_.max_step_ = std::max(desc_.max_step_, 0.0f);
    if (desc_.max_.x <= desc_.min_.x || desc_.max_.z <= desc_.min_.z) {
        return;
    }
    const float span_x = desc_.max_.x - desc_.min_.x;
    const float span_z = desc_.max_.z - desc_.min_.z;
    const auto max_dimension = static_cast<std::uint64_t>(desc_.max_nodes_);
    const auto width = static_cast<std::uint64_t>(std::ceil(span_x / desc_.cell_size_));
    const auto depth = static_cast<std::uint64_t>(std::ceil(span_z / desc_.cell_size_));
    if (width == 0U || depth == 0U || width * depth > max_dimension) {
        return;
    }
    width_ = static_cast<std::uint32_t>(width);
    depth_ = static_cast<std::uint32_t>(depth);
    cells_.assign(static_cast<std::size_t>(width_) * depth_, {});
    centers_.resize(cells_.size());
    for (std::uint32_t z = 0; z < depth_; ++z) {
        for (std::uint32_t x = 0; x < width_; ++x) {
            centers_[static_cast<std::size_t>(z) * width_ + x] =
                {desc_.min_.x + (static_cast<float>(x) + 0.5f) * desc_.cell_size_,
                 0.0f,
                 desc_.min_.z + (static_cast<float>(z) + 0.5f) * desc_.cell_size_};
        }
    }
}

void NavGrid::build(ow::physics::World& world) {
    if (cells_.empty()) {
        return;
    }
    const float ray_length = desc_.max_.y - desc_.min_.y;
    for (std::uint32_t z = 0; z < depth_; ++z) {
        for (std::uint32_t x = 0; x < width_; ++x) {
            Cell& cell = cells_[static_cast<std::size_t>(z) * width_ + x];
            const glm::vec3& center = centers_[static_cast<std::size_t>(z) * width_ + x];
            const glm::vec3 from{center.x, desc_.max_.y, center.z};
            const glm::vec3 to{center.x, desc_.min_.y, center.z};
            float distance = 0.0f;
            if (!world.raycast(from, to, distance) || distance >= ray_length) {
                cell.walkable_ = false;
                continue;
            }
            const float ground = desc_.max_.y - distance;
            cell.height_ = ground;
            // 双层球体近似胶囊净空：膝部与胸口各一个球
            const glm::vec3 low{center.x, ground + desc_.agent_radius_, center.z};
            const glm::vec3 high{center.x,
                                 ground + std::max(desc_.agent_height_ - desc_.agent_radius_,
                                                   desc_.agent_radius_),
                                 center.z};
            cell.walkable_ = !world.overlapSphere(low, desc_.agent_radius_) &&
                             !world.overlapSphere(high, desc_.agent_radius_);
        }
    }
    // 台阶/坡度：相邻格子高差过大则阻断
    for (std::uint32_t z = 0; z < depth_; ++z) {
        for (std::uint32_t x = 0; x < width_; ++x) {
            Cell& cell = cells_[static_cast<std::size_t>(z) * width_ + x];
            if (!cell.walkable_) {
                continue;
            }
            const std::int32_t neighbors[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& offset : neighbors) {
                const int nx = static_cast<int>(x) + offset[0];
                const int nz = static_cast<int>(z) + offset[1];
                if (nx < 0 || nz < 0 || nx >= static_cast<int>(width_) ||
                    nz >= static_cast<int>(depth_)) {
                    continue;
                }
                const Cell& neighbor =
                    cells_[static_cast<std::size_t>(nz) * width_ + static_cast<std::uint32_t>(nx)];
                if (neighbor.walkable_ &&
                    std::abs(neighbor.height_ - cell.height_) > desc_.max_step_) {
                    cell.walkable_ = false;
                    break;
                }
            }
        }
    }
}

void NavGrid::setBlocked(const glm::vec3& min, const glm::vec3& max,
                          bool blocked) noexcept {
    if (width_ == 0 || depth_ == 0) {
        return;
    }
    const float min_x = std::min(min.x, max.x);
    const float max_x = std::max(min.x, max.x);
    const float min_z = std::min(min.z, max.z);
    const float max_z = std::max(min.z, max.z);
    if (max_x < desc_.min_.x || min_x > desc_.max_.x ||
        max_z < desc_.min_.z || min_z > desc_.max_.z) {
        return;
    }
    const auto to_cell = [&](float world, float origin, std::uint32_t count) {
        const int value = static_cast<int>(std::floor((world - origin) / desc_.cell_size_));
        return static_cast<std::uint32_t>(std::clamp(value, 0, static_cast<int>(count) - 1));
    };
    const std::uint32_t x0 = to_cell(min_x, desc_.min_.x, width_);
    const std::uint32_t x1 = to_cell(max_x, desc_.min_.x, width_);
    const std::uint32_t z0 = to_cell(min_z, desc_.min_.z, depth_);
    const std::uint32_t z1 = to_cell(max_z, desc_.min_.z, depth_);
    for (std::uint32_t z = z0; z <= z1; ++z) {
        for (std::uint32_t x = x0; x <= x1; ++x) {
            cells_[static_cast<std::size_t>(z) * width_ + x].dynamic_blocked_ = blocked;
        }
    }
}

bool NavGrid::walkable(std::uint32_t x, std::uint32_t z) const noexcept {
    if (x >= width_ || z >= depth_) {
        return false;
    }
    return cellWalkable(static_cast<std::size_t>(z) * width_ + x);
}

const glm::vec3& NavGrid::cellCenter(std::uint32_t x, std::uint32_t z) const noexcept {
    static const glm::vec3 fallback{0.0f};
    if (x >= width_ || z >= depth_) {
        return fallback;
    }
    return centers_[static_cast<std::size_t>(z) * width_ + x];
}

std::uint32_t NavGrid::width() const noexcept {
    return width_;
}

std::uint32_t NavGrid::depth() const noexcept {
    return depth_;
}

std::size_t NavGrid::walkableCount() const noexcept {
    std::size_t count = 0;
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        count += cellWalkable(index) ? 1U : 0U;
    }
    return count;
}

bool NavGrid::cellCoords(const glm::vec3& world, int& x, int& z) const noexcept {
    if (width_ == 0 || depth_ == 0) {
        return false;
    }
    x = static_cast<int>(std::floor((world.x - desc_.min_.x) / desc_.cell_size_));
    z = static_cast<int>(std::floor((world.z - desc_.min_.z) / desc_.cell_size_));
    return x >= 0 && z >= 0 && x < static_cast<int>(width_) && z < static_cast<int>(depth_);
}

int NavGrid::nearestWalkable(int x, int z, int radius) const {
    if (walkable(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z))) {
        return z * static_cast<int>(width_) + x;
    }
    for (int ring = 1; ring <= radius; ++ring) {
        for (int dz = -ring; dz <= ring; ++dz) {
            for (int dx = -ring; dx <= ring; ++dx) {
                if (std::abs(dx) != ring && std::abs(dz) != ring) {
                    continue;
                }
                const int nx = x + dx;
                const int nz = z + dz;
                if (nx < 0 || nz < 0 || nx >= static_cast<int>(width_) ||
                    nz >= static_cast<int>(depth_)) {
                    continue;
                }
                if (walkable(static_cast<std::uint32_t>(nx), static_cast<std::uint32_t>(nz))) {
                    return nz * static_cast<int>(width_) + nx;
                }
            }
        }
    }
    return -1;
}

bool NavGrid::findPath(const glm::vec3& start, const glm::vec3& end,
                       std::vector<glm::vec3>& out_path) const {
    out_path.clear();
    int start_x = 0;
    int start_z = 0;
    int end_x = 0;
    int end_z = 0;
    if (!cellCoords(start, start_x, start_z) || !cellCoords(end, end_x, end_z)) {
        return false;
    }
    const int start_index = nearestWalkable(start_x, start_z, 4);
    const int end_index = nearestWalkable(end_x, end_z, 4);
    if (start_index < 0 || end_index < 0) {
        return false;
    }
    const std::size_t node_count = cells_.size();
    std::vector<float> best(node_count, kInfinity);
    std::vector<int> parent(node_count, -1);
    using Entry = std::pair<float, int>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
    const auto heuristic = [&](int index) {
        const int x = index % static_cast<int>(width_);
        const int z = index / static_cast<int>(width_);
        const int tx = end_index % static_cast<int>(width_);
        const int tz = end_index / static_cast<int>(width_);
        return std::sqrt(static_cast<float>((x - tx) * (x - tx) + (z - tz) * (z - tz)));
    };
    best[start_index] = 0.0f;
    open.push({heuristic(start_index), start_index});
    const std::int32_t offsets[8][2] = {{1, 0},  {-1, 0}, {0, 1},  {0, -1},
                                        {1, 1},  {1, -1}, {-1, 1}, {-1, -1}};
    while (!open.empty()) {
        const auto [priority, current] = open.top();
        (void)priority;
        open.pop();
        if (current == end_index) {
            break;
        }
        const int cx = current % static_cast<int>(width_);
        const int cz = current / static_cast<int>(width_);
        for (const auto& offset : offsets) {
            const int nx = cx + offset[0];
            const int nz = cz + offset[1];
            if (nx < 0 || nz < 0 || nx >= static_cast<int>(width_) ||
                nz >= static_cast<int>(depth_)) {
                continue;
            }
            const int neighbor = nz * static_cast<int>(width_) + nx;
            if (!cellWalkable(static_cast<std::size_t>(neighbor))) {
                continue;
            }
            const bool diagonal = offset[0] != 0 && offset[1] != 0;
            if (diagonal &&
                (!walkable(static_cast<std::uint32_t>(cx + offset[0]),
                           static_cast<std::uint32_t>(cz)) ||
                 !walkable(static_cast<std::uint32_t>(cx),
                           static_cast<std::uint32_t>(cz + offset[1])))) {
                continue;
            }
            const float step = diagonal ? 1.41421356f : 1.0f;
            const float candidate = best[static_cast<std::size_t>(current)] + step;
            if (candidate < best[static_cast<std::size_t>(neighbor)]) {
                best[static_cast<std::size_t>(neighbor)] = candidate;
                parent[static_cast<std::size_t>(neighbor)] = current;
                open.push({candidate + heuristic(neighbor), neighbor});
            }
        }
    }
    if (parent[static_cast<std::size_t>(end_index)] < 0 && end_index != start_index) {
        return false;
    }
    std::vector<int> cell_path;
    for (int node = end_index; node >= 0; node = parent[static_cast<std::size_t>(node)]) {
        cell_path.push_back(node);
        if (node == start_index) {
            break;
        }
        if (cell_path.size() > node_count) {
            return false;
        }
    }
    std::reverse(cell_path.begin(), cell_path.end());
    out_path.reserve(cell_path.size());
    for (int node : cell_path) {
        const std::uint32_t x = static_cast<std::uint32_t>(node % static_cast<int>(width_));
        const std::uint32_t z = static_cast<std::uint32_t>(node / static_cast<int>(width_));
        glm::vec3 point = centers_[static_cast<std::size_t>(z) * width_ + x];
        point.y = cells_[static_cast<std::size_t>(z) * width_ + x].height_ + 0.02f;
        out_path.push_back(point);
    }
    smoothPath(out_path);
    if (!out_path.empty()) {
        out_path.front() = start;
        out_path.back() = end;
    }
    return true;
}

bool NavGrid::lineWalkable(const glm::vec3& from, const glm::vec3& to) const {
    const float distance = glm::length(to - from);
    const int steps = std::max(1, static_cast<int>(std::ceil(distance / (desc_.cell_size_ * 0.5f))));
    int previous_x = 0;
    int previous_z = 0;
    bool has_previous = false;
    float previous_height = 0.0f;
    for (int step = 0; step <= steps; ++step) {
        const float t = static_cast<float>(step) / static_cast<float>(steps);
        const glm::vec3 point = glm::mix(from, to, t);
        int x = 0;
        int z = 0;
        if (!cellCoords(point, x, z)) {
            return false;
        }
        if (!walkable(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z))) {
            return false;
        }
        const float height = cells_[static_cast<std::size_t>(z) * width_ + static_cast<std::uint32_t>(x)].height_;
        if (has_previous && (x != previous_x || z != previous_z) &&
            std::abs(height - previous_height) > desc_.max_step_) {
            return false;
        }
        previous_x = x;
        previous_z = z;
        previous_height = height;
        has_previous = true;
    }
    return true;
}

void NavGrid::smoothPath(std::vector<glm::vec3>& path) const {
    if (path.size() <= 2) {
        return;
    }
    std::vector<glm::vec3> smoothed;
    smoothed.push_back(path.front());
    std::size_t anchor = 0;
    while (anchor + 1 < path.size()) {
        std::size_t best = anchor + 1;
        for (std::size_t candidate = path.size() - 1; candidate > anchor + 1; --candidate) {
            if (lineWalkable(path[anchor], path[candidate])) {
                best = candidate;
                break;
            }
        }
        smoothed.push_back(path[best]);
        anchor = best;
    }
    path.swap(smoothed);
}

} // namespace nav_grid

namespace {

struct NavGridModule final : ow::plugin::Module {};

} // namespace

OW_PLUGIN(nav_grid, NavGridModule);
