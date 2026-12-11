// 多边形导航网格实现。

#include "nav_mesh.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>

namespace nav_mesh {
namespace {

constexpr float kAreaEpsilon = 1e-6f;

float cross2(const glm::vec2& left, const glm::vec2& right) {
    return left.x * right.y - left.y * right.x;
}

float triangleArea(const Triangle& triangle) {
    return std::abs(cross2(triangle.b_ - triangle.a_, triangle.c_ - triangle.a_)) * 0.5f;
}

bool pointInTriangle(const glm::vec2& point, const Triangle& triangle) {
    const float d0 = cross2(triangle.b_ - triangle.a_, point - triangle.a_);
    const float d1 = cross2(triangle.c_ - triangle.b_, point - triangle.b_);
    const float d2 = cross2(triangle.a_ - triangle.c_, point - triangle.c_);
    const bool has_negative = d0 < 0.0f || d1 < 0.0f || d2 < 0.0f;
    const bool has_positive = d0 > 0.0f || d1 > 0.0f || d2 > 0.0f;
    return !(has_negative && has_positive);
}

float distanceToSegment(const glm::vec2& point, const glm::vec2& from,
                        const glm::vec2& to) {
    const glm::vec2 direction = to - from;
    const float length_squared = glm::dot(direction, direction);
    if (length_squared <= kAreaEpsilon) {
        return glm::length(point - from);
    }
    const float t = std::clamp(glm::dot(point - from, direction) / length_squared, 0.0f,
                               1.0f);
    return glm::length(point - (from + direction * t));
}

glm::vec2 centroid(const Triangle& triangle) {
    return (triangle.a_ + triangle.b_ + triangle.c_) / 3.0f;
}

// 顶点量化成单个 64 位 key（x 高 32 位、y 低 32 位）；共享边要求坐标一致
using VertexKey = std::int64_t;
using EdgeKey = std::pair<VertexKey, VertexKey>;

VertexKey vertexKey(const glm::vec2& point) {
    constexpr double kScale = 10000.0;
    const auto x = static_cast<std::int64_t>(std::llround(point.x * kScale));
    const auto y = static_cast<std::int64_t>(std::llround(point.y * kScale));
    return (x << 32) ^ (y & 0xFFFFFFFFLL);
}

EdgeKey edgeKey(const VertexKey& first, const VertexKey& second) {
    return first <= second ? EdgeKey{first, second} : EdgeKey{second, first};
}

struct EdgeHash {
    std::size_t operator()(const EdgeKey& key) const noexcept {
        const std::size_t first = std::hash<std::int64_t>{}(key.first);
        const std::size_t second = std::hash<std::int64_t>{}(key.second);
        return first ^ (second + 0x9E3779B97F4A7C15ULL + (first << 6U) + (first >> 2U));
    }
};

std::array<glm::vec2, 2> edgeVertices(const Triangle& triangle, int edge) {
    switch (edge) {
        case 0:
            return {triangle.a_, triangle.b_};
        case 1:
            return {triangle.b_, triangle.c_};
        default:
            return {triangle.c_, triangle.a_};
    }
}

// 2D 叉积方向：a、b、c 的转向（>0 逆时针）
float triarea2(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c) {
    return cross2(b - a, c - a);
}

} // namespace

bool NavMesh::addChunk(std::uint32_t chunk_id, std::span<const Triangle> triangles) {
    removeChunk(chunk_id);
    std::size_t added = 0;
    for (const Triangle& triangle : triangles) {
        if (triangleArea(triangle) <= kAreaEpsilon) {
            continue;  // 退化三角形无法提供导航
        }
        cells_.push_back(Cell{.triangle_ = triangle, .chunk_ = chunk_id});
        ++added;
    }
    if (added == 0) {
        return false;
    }
    chunks_.push_back(chunk_id);
    rebuildAdjacency();
    return true;
}

void NavMesh::removeChunk(std::uint32_t chunk_id) {
    if (std::find(chunks_.begin(), chunks_.end(), chunk_id) == chunks_.end()) {
        return;
    }
    std::erase_if(cells_,
                  [chunk_id](const Cell& cell) { return cell.chunk_ == chunk_id; });
    chunks_.erase(std::remove(chunks_.begin(), chunks_.end(), chunk_id), chunks_.end());
    rebuildAdjacency();
}

void NavMesh::clear() {
    cells_.clear();
    chunks_.clear();
}

void NavMesh::rebuildAdjacency() {
    for (Cell& cell : cells_) {
        cell.neighbors_ = {-1, -1, -1};
    }
    // 边 key -> (cell, edge)；第二次出现时双向连接
    std::unordered_map<EdgeKey, std::pair<std::int32_t, std::int32_t>, EdgeHash> edges;
    edges.reserve(cells_.size() * 3);
    for (std::size_t cell_index = 0; cell_index < cells_.size(); ++cell_index) {
        Cell& cell = cells_[cell_index];
        for (int edge = 0; edge < 3; ++edge) {
            const std::array<glm::vec2, 2> vertices = edgeVertices(cell.triangle_, edge);
            const EdgeKey key = edgeKey(vertexKey(vertices[0]), vertexKey(vertices[1]));
            const auto found = edges.find(key);
            if (found == edges.end()) {
                edges.emplace(
                    key, std::pair<std::int32_t, std::int32_t>{
                             static_cast<std::int32_t>(cell_index),
                             static_cast<std::int32_t>(edge)});
                continue;
            }
            const auto [other_cell, other_edge] = found->second;
            if (other_cell < 0) {
                continue;
            }
            cell.neighbors_[static_cast<std::size_t>(edge)] = other_cell;
            cells_[static_cast<std::size_t>(other_cell)]
                .neighbors_[static_cast<std::size_t>(other_edge)] =
                static_cast<std::int32_t>(cell_index);
            found->second = {-1, -1};  // 一条边最多两个三角形
        }
    }
}

std::optional<std::uint32_t> NavMesh::findTriangle(const glm::vec2& point) const {
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        if (pointInTriangle(point, cells_[index].triangle_)) {
            return static_cast<std::uint32_t>(index);
        }
    }
    return std::nullopt;
}

bool NavMesh::contains(const glm::vec2& point) const {
    return findTriangle(point).has_value();
}

std::optional<std::uint32_t> NavMesh::nearestTriangle(const glm::vec2& point) const {
    float best_distance = std::numeric_limits<float>::max();
    std::optional<std::uint32_t> best;
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        const Triangle& triangle = cells_[index].triangle_;
        const float distance =
            std::min({distanceToSegment(point, triangle.a_, triangle.b_),
                      distanceToSegment(point, triangle.b_, triangle.c_),
                      distanceToSegment(point, triangle.c_, triangle.a_)});
        if (distance < best_distance) {
            best_distance = distance;
            best = static_cast<std::uint32_t>(index);
        }
    }
    return best;
}

std::vector<std::uint32_t> NavMesh::findTrianglePath(std::uint32_t start,
                                                     std::uint32_t goal) const {
    if (start >= cells_.size() || goal >= cells_.size()) {
        return {};
    }
    if (start == goal) {
        return {start};
    }
    const std::size_t count = cells_.size();
    std::vector<float> cost(count, std::numeric_limits<float>::max());
    std::vector<std::int32_t> came_from(count, -1);
    std::vector<bool> closed(count, false);
    using QueueItem = std::pair<float, std::uint32_t>;
    std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<>> open;

    const glm::vec2 goal_centroid = centroid(cells_[goal].triangle_);
    const auto heuristic = [&](std::uint32_t cell) {
        return glm::length(centroid(cells_[cell].triangle_) - goal_centroid);
    };
    cost[start] = 0.0f;
    open.emplace(heuristic(start), start);
    while (!open.empty()) {
        const auto [estimate, current] = open.top();
        open.pop();
        if (closed[current]) {
            continue;
        }
        closed[current] = true;
        if (current == goal) {
            break;
        }
        const Cell& cell = cells_[current];
        for (const std::int32_t neighbor : cell.neighbors_) {
            if (neighbor < 0) {
                continue;
            }
            const auto next = static_cast<std::uint32_t>(neighbor);
            if (closed[next]) {
                continue;
            }
            const float step =
                glm::length(centroid(cells_[next].triangle_) - centroid(cell.triangle_));
            const float next_cost = cost[current] + step;
            if (next_cost >= cost[next]) {
                continue;
            }
            cost[next] = next_cost;
            came_from[next] = static_cast<std::int32_t>(current);
            open.emplace(next_cost + heuristic(next), next);
        }
    }
    if (!closed[goal]) {
        return {};
    }
    std::vector<std::uint32_t> path;
    for (std::int32_t cell = static_cast<std::int32_t>(goal); cell >= 0;
         cell = came_from[static_cast<std::size_t>(cell)]) {
        path.push_back(static_cast<std::uint32_t>(cell));
        if (cell == static_cast<std::int32_t>(start)) {
            break;
        }
    }
    std::reverse(path.begin(), path.end());
    return path;
}

std::vector<glm::vec2> NavMesh::findPath(const glm::vec2& start,
                                         const glm::vec2& end) const {
    const std::optional<std::uint32_t> start_cell = findTriangle(start);
    const std::optional<std::uint32_t> end_cell = findTriangle(end);
    if (!start_cell.has_value() || !end_cell.has_value()) {
        return {};
    }
    if (*start_cell == *end_cell) {
        return {start, end};
    }
    const std::vector<std::uint32_t> triangles = findTrianglePath(*start_cell, *end_cell);
    if (triangles.empty()) {
        return {};
    }

    // 门户 = 相邻三角形的共享边；统一为行进方向（left/right）
    struct Portal {
        glm::vec2 left_;
        glm::vec2 right_;
    };
    std::vector<Portal> portals;
    portals.reserve(triangles.size() - 1);
    for (std::size_t i = 0; i + 1 < triangles.size(); ++i) {
        const Cell& current = cells_[triangles[i]];
        const Cell& next = cells_[triangles[i + 1]];
        int shared_edge = -1;
        for (int edge = 0; edge < 3; ++edge) {
            if (current.neighbors_[static_cast<std::size_t>(edge)] ==
                static_cast<std::int32_t>(triangles[i + 1])) {
                shared_edge = edge;
                break;
            }
        }
        if (shared_edge < 0) {
            return {start, end};  // 邻接异常：退化为直线
        }
        const std::array<glm::vec2, 2> vertices =
            edgeVertices(current.triangle_, shared_edge);
        const glm::vec2 direction =
            centroid(next.triangle_) - centroid(current.triangle_);
        glm::vec2 left = vertices[0];
        glm::vec2 right = vertices[1];
        if (cross2(right - left, direction) < 0.0f) {
            std::swap(left, right);
        }
        portals.push_back({left, right});
    }

    // 漏斗算法（简单拐角）：从起点开始逐步收紧左右边界
    std::vector<glm::vec2> path;
    path.push_back(start);
    glm::vec2 apex = start;
    glm::vec2 left = start;
    glm::vec2 right = start;
    int apex_index = -1;
    int left_index = -1;
    int right_index = -1;
    for (int i = 0; i < static_cast<int>(portals.size()); ++i) {
        const glm::vec2 portal_left = portals[static_cast<std::size_t>(i)].left_;
        const glm::vec2 portal_right = portals[static_cast<std::size_t>(i)].right_;
        // 右侧收紧
        if (triarea2(apex, right, portal_right) <= 0.0f) {
            if (apex == right || triarea2(apex, left, portal_right) > 0.0f) {
                right = portal_right;
                right_index = i;
            } else {
                // 右侧越过左侧：左侧拐点确认
                path.push_back(left);
                apex = left;
                apex_index = left_index;
                left = apex;
                right = apex;
                left_index = apex_index;
                right_index = apex_index;
                i = apex_index;
                continue;
            }
        }
        // 左侧收紧
        if (triarea2(apex, left, portal_left) >= 0.0f) {
            if (apex == left || triarea2(apex, right, portal_left) < 0.0f) {
                left = portal_left;
                left_index = i;
            } else {
                path.push_back(right);
                apex = right;
                apex_index = right_index;
                left = apex;
                right = apex;
                left_index = apex_index;
                right_index = apex_index;
                i = apex_index;
                continue;
            }
        }
    }
    path.push_back(end);

    // 去掉重复点
    std::vector<glm::vec2> cleaned;
    cleaned.reserve(path.size());
    for (const glm::vec2& point : path) {
        if (cleaned.empty() || glm::length(point - cleaned.back()) > 1e-4f) {
            cleaned.push_back(point);
        }
    }

    // 视线拉直：A* 的三角形序列可能呈阶梯状，漏斗结果受序列约束；
    // 对线段采样检查是否始终在网格内，跨越尽量远的点缩短路径
    const auto segmentInside = [this](const glm::vec2& from, const glm::vec2& to) {
        const float length = glm::length(to - from);
        const int steps = std::max(8, static_cast<int>(std::ceil(length / 0.25f)));
        for (int step = 0; step <= steps; ++step) {
            const float t = static_cast<float>(step) / static_cast<float>(steps);
            if (!contains(from + (to - from) * t)) {
                return false;
            }
        }
        return true;
    };
    std::vector<glm::vec2> simplified;
    simplified.push_back(cleaned.front());
    std::size_t current = 0;
    while (current + 1 < cleaned.size()) {
        std::size_t farthest = cleaned.size() - 1;
        while (farthest > current + 1 && !segmentInside(cleaned[current], cleaned[farthest])) {
            --farthest;
        }
        simplified.push_back(cleaned[farthest]);
        current = farthest;
    }
    return simplified;
}

} // namespace nav_mesh
