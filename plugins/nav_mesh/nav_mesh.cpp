// 多边形导航网格实现：三角形输入、凸多边形合并、A*、漏斗与视线拉直。

#include "nav_mesh.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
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
    return cross2(triangle.b_ - triangle.a_, triangle.c_ - triangle.a_) * 0.5f;
}

bool pointInConvexPolygon(const glm::vec2& point,
                          const std::vector<glm::vec2>& vertices) {
    if (vertices.size() < 3) {
        return false;
    }
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const glm::vec2& from = vertices[i];
        const glm::vec2& to = vertices[(i + 1) % vertices.size()];
        if (cross2(to - from, point - from) < -1e-5f) {
            return false;
        }
    }
    return true;
}

bool isConvex(const std::vector<glm::vec2>& vertices) {
    if (vertices.size() < 3) {
        return false;
    }
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const glm::vec2& a = vertices[i];
        const glm::vec2& b = vertices[(i + 1) % vertices.size()];
        const glm::vec2& c = vertices[(i + 2) % vertices.size()];
        if (cross2(b - a, c - b) < -1e-5f) {
            return false;
        }
    }
    return true;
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

glm::vec2 centroid(const std::vector<glm::vec2>& vertices) {
    glm::vec2 sum(0.0f);
    for (const glm::vec2& vertex : vertices) {
        sum += vertex;
    }
    return sum / static_cast<float>(vertices.size());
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

// 2D 叉积方向：a、b、c 的转向（>0 逆时针）
float triarea2(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c) {
    return cross2(b - a, c - a);
}

bool isWalkable(const Triangle3D& triangle, const WalkableOptions& options) {
    const glm::vec3 normal =
        glm::cross(triangle.b_ - triangle.a_, triangle.c_ - triangle.a_);
    const float length = glm::length(normal);
    if (length <= kAreaEpsilon) {
        return false;  // 退化三角形
    }
    const float slope_cosine = std::abs(normal.y) / length;
    const float limit_cosine =
        std::cos(glm::radians(std::clamp(options.max_slope_degrees_, 0.0f, 90.0f)));
    if (slope_cosine < limit_cosine) {
        return false;
    }
    const float min_y = std::min({triangle.a_.y, triangle.b_.y, triangle.c_.y});
    const float max_y = std::max({triangle.a_.y, triangle.b_.y, triangle.c_.y});
    return min_y >= options.min_height_ && max_y <= options.max_height_;
}

} // namespace

std::vector<Triangle> walkableTriangles(std::span<const Triangle3D> triangles,
                                        const WalkableOptions& options) {
    std::vector<Triangle> result;
    result.reserve(triangles.size());
    for (const Triangle3D& triangle : triangles) {
        if (!isWalkable(triangle, options)) {
            continue;
        }
        result.push_back(Triangle{glm::vec2(triangle.a_.x, triangle.a_.z),
                                  glm::vec2(triangle.b_.x, triangle.b_.z),
                                  glm::vec2(triangle.c_.x, triangle.c_.z)});
    }
    return result;
}

std::vector<Triangle> walkableTrianglesFromMesh(std::span<const glm::vec3> vertices,
                                                std::span<const std::uint32_t> indices,
                                                const WalkableOptions& options) {
    std::vector<Triangle3D> triangles;
    triangles.reserve(indices.size() / 3U);
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        if (indices[i] >= vertices.size() || indices[i + 1] >= vertices.size() ||
            indices[i + 2] >= vertices.size()) {
            continue;
        }
        triangles.push_back(Triangle3D{vertices[indices[i]], vertices[indices[i + 1]],
                                       vertices[indices[i + 2]]});
    }
    return walkableTriangles(triangles, options);
}

bool NavMesh::addChunk(std::uint32_t chunk_id, std::span<const Triangle> triangles) {
    removeChunk(chunk_id);
    std::size_t added = 0;
    for (const Triangle& triangle : triangles) {
        const float area = triangleArea(triangle);
        if (std::abs(area) <= kAreaEpsilon) {
            continue;  // 退化三角形无法提供导航
        }
        Cell cell;
        cell.chunk_ = chunk_id;
        // 统一为 CCW 顶点环
        cell.vertices_ = {triangle.a_, triangle.b_, triangle.c_};
        if (area < 0.0f) {
            std::swap(cell.vertices_[1], cell.vertices_[2]);
        }
        cells_.push_back(std::move(cell));
        ++added;
    }
    if (added == 0) {
        return false;
    }
    chunks_.push_back(chunk_id);
    // 清理旧分块的 T-junction 共线点，再合并所有单元
    stripCollinear();
    int guard = 0;
    while (mergePass() && guard++ < 64) {
    }
    // 合并后对齐 T-junction 顶点，邻接才能完整匹配
    alignTJunctions();
    rebuildAdjacency();
    return true;
}

void NavMesh::removeChunk(std::uint32_t chunk_id) {
    if (std::find(chunks_.begin(), chunks_.end(), chunk_id) == chunks_.end()) {
        return;
    }
    std::erase_if(cells_, [chunk_id](const Cell& cell) {
        return cell.chunk_ == chunk_id;
    });
    chunks_.erase(std::remove(chunks_.begin(), chunks_.end(), chunk_id), chunks_.end());
    rebuildAdjacency();
}

void NavMesh::clear() {
    cells_.clear();
    chunks_.clear();
}

void NavMesh::stripCollinear() {
    for (Cell& cell : cells_) {
        if (cell.vertices_.size() <= 3) {
            continue;
        }
        std::vector<glm::vec2> cleaned;
        const std::size_t count = cell.vertices_.size();
        for (std::size_t i = 0; i < count; ++i) {
            const glm::vec2& previous = cell.vertices_[(i + count - 1) % count];
            const glm::vec2& current = cell.vertices_[i];
            const glm::vec2& next = cell.vertices_[(i + 1) % count];
            if (std::abs(cross2(current - previous, next - current)) > 1e-6f) {
                cleaned.push_back(current);
            }
        }
        if (cleaned.size() >= 3) {
            cell.vertices_ = std::move(cleaned);
        }
    }
}

void NavMesh::alignTJunctions() {
    // 全局顶点（按 1e-4 量化去重）
    std::unordered_map<VertexKey, glm::vec2> unique;
    for (const Cell& cell : cells_) {
        for (const glm::vec2& vertex : cell.vertices_) {
            unique[vertexKey(vertex)] = vertex;
        }
    }
    std::vector<glm::vec2> points;
    points.reserve(unique.size());
    for (const auto& [key, vertex] : unique) {
        points.push_back(vertex);
    }
    for (Cell& cell : cells_) {
        const std::size_t count = cell.vertices_.size();
        if (count < 3) {
            continue;
        }
        std::vector<glm::vec2> result;
        result.reserve(count + 4);
        for (std::size_t i = 0; i < count; ++i) {
            const glm::vec2& from = cell.vertices_[i];
            const glm::vec2& to = cell.vertices_[(i + 1) % count];
            result.push_back(from);
            const glm::vec2 edge = to - from;
            const float length_squared = glm::dot(edge, edge);
            if (length_squared <= 1e-8f) {
                continue;
            }
            const float length = std::sqrt(length_squared);
            std::vector<std::pair<float, glm::vec2>> inserts;
            const float min_x = std::min(from.x, to.x) - 1e-4f;
            const float max_x = std::max(from.x, to.x) + 1e-4f;
            const float min_y = std::min(from.y, to.y) - 1e-4f;
            const float max_y = std::max(from.y, to.y) + 1e-4f;
            for (const glm::vec2& point : points) {
                if (point.x < min_x || point.x > max_x || point.y < min_y ||
                    point.y > max_y) {
                    continue;
                }
                const float t = glm::dot(point - from, edge) / length_squared;
                if (t <= 1e-5f || t >= 1.0f - 1e-5f) {
                    continue;
                }
                if (std::abs(cross2(edge, point - from)) / length > 1e-4f) {
                    continue;
                }
                inserts.emplace_back(t, point);
            }
            std::sort(inserts.begin(), inserts.end(),
                      [](const auto& left, const auto& right) {
                          return left.first < right.first;
                      });
            for (const auto& [t, point] : inserts) {
                result.push_back(point);
            }
        }
        cell.vertices_ = std::move(result);
    }
}

bool NavMesh::mergePass() {
    if (cells_.size() < 2) {
        return false;
    }
    // 边 key -> (cell, edge)；同一 key 第二次出现即共享边
    std::unordered_map<EdgeKey, std::pair<std::int32_t, std::int32_t>, EdgeHash> edges;
    edges.reserve(cells_.size() * 4);
    struct Candidate {
        std::int32_t first_cell_;
        std::int32_t first_edge_;
        std::int32_t second_cell_;
        std::int32_t second_edge_;
    };
    std::vector<Candidate> candidates;
    for (std::size_t cell_index = 0; cell_index < cells_.size(); ++cell_index) {
        const Cell& cell = cells_[cell_index];
        for (std::size_t edge = 0; edge < cell.vertices_.size(); ++edge) {
            const glm::vec2& from = cell.vertices_[edge];
            const glm::vec2& to = cell.vertices_[(edge + 1) % cell.vertices_.size()];
            const EdgeKey key = edgeKey(vertexKey(from), vertexKey(to));
            const auto found = edges.find(key);
            if (found == edges.end()) {
                edges.emplace(key, std::pair{static_cast<std::int32_t>(cell_index),
                                             static_cast<std::int32_t>(edge)});
                continue;
            }
            if (found->second.first < 0) {
                continue;
            }
            candidates.push_back(Candidate{
                found->second.first, found->second.second,
                static_cast<std::int32_t>(cell_index), static_cast<std::int32_t>(edge)});
            found->second = {-1, -1};
        }
    }
    if (candidates.empty()) {
        return false;
    }
    std::vector<bool> merged(cells_.size(), false);
    std::vector<Cell> result;
    result.reserve(cells_.size());
    bool changed = false;
    for (const Candidate& candidate : candidates) {
        const auto first_index = static_cast<std::size_t>(candidate.first_cell_);
        const auto second_index = static_cast<std::size_t>(candidate.second_cell_);
        if (merged[first_index] || merged[second_index]) {
            continue;
        }
        const Cell& first = cells_[first_index];
        const Cell& second = cells_[second_index];
        const std::size_t first_size = first.vertices_.size();
        const std::size_t second_size = second.vertices_.size();
        const auto first_edge = static_cast<std::size_t>(candidate.first_edge_);
        const auto second_edge = static_cast<std::size_t>(candidate.second_edge_);
        // 共享边方向相反：first[first_edge+1] == second[second_edge]，
        // first[first_edge] == second[second_edge+1]
        std::vector<glm::vec2> ring;
        ring.reserve(first_size + second_size - 2);
        // first 从 first_edge+1 绕一圈
        for (std::size_t i = 0; i < first_size; ++i) {
            ring.push_back(first.vertices_[(first_edge + 1 + i) % first_size]);
        }
        // second 从 second_edge+2 开始，跳过两个共享端点
        for (std::size_t i = 0; i + 2 < second_size; ++i) {
            ring.push_back(second.vertices_[(second_edge + 2 + i) % second_size]);
        }
        // 移除共线顶点（合并后内部边的残留）：否则相邻多边形的共享边会被
        // 共线点拆成多段，后续合并会产生重复顶点
        std::vector<glm::vec2> cleaned;
        const std::size_t ring_size = ring.size();
        cleaned.reserve(ring_size);
        for (std::size_t i = 0; i < ring_size; ++i) {
            const glm::vec2& previous = ring[(i + ring_size - 1) % ring_size];
            const glm::vec2& current = ring[i];
            const glm::vec2& next = ring[(i + 1) % ring_size];
            if (std::abs(cross2(current - previous, next - current)) > 1e-6f) {
                cleaned.push_back(current);
            }
        }
        if (cleaned.size() < 3 || !isConvex(cleaned)) {
            continue;
        }
        ring = std::move(cleaned);
        Cell merged_cell;
        merged_cell.chunk_ = first.chunk_;
        merged_cell.vertices_ = std::move(ring);
        result.push_back(std::move(merged_cell));
        merged[first_index] = true;
        merged[second_index] = true;
        changed = true;
    }
    if (!changed) {
        return false;
    }
    // 保留未合并的单元
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        if (!merged[index]) {
            result.push_back(std::move(cells_[index]));
        }
    }
    cells_ = std::move(result);
    return true;
}

void NavMesh::rebuildAdjacency() {
    for (Cell& cell : cells_) {
        cell.neighbors_.assign(cell.vertices_.size(), -1);
    }
    std::unordered_map<EdgeKey, std::pair<std::int32_t, std::int32_t>, EdgeHash> edges;
    edges.reserve(cells_.size() * 4);
    for (std::size_t cell_index = 0; cell_index < cells_.size(); ++cell_index) {
        Cell& cell = cells_[cell_index];
        for (std::size_t edge = 0; edge < cell.vertices_.size(); ++edge) {
            const glm::vec2& from = cell.vertices_[edge];
            const glm::vec2& to = cell.vertices_[(edge + 1) % cell.vertices_.size()];
            const EdgeKey key = edgeKey(vertexKey(from), vertexKey(to));
            const auto found = edges.find(key);
            if (found == edges.end()) {
                edges.emplace(key, std::pair{static_cast<std::int32_t>(cell_index),
                                             static_cast<std::int32_t>(edge)});
                continue;
            }
            const auto [other_cell, other_edge] = found->second;
            if (other_cell < 0) {
                continue;
            }
            cell.neighbors_[edge] = other_cell;
            cells_[static_cast<std::size_t>(other_cell)]
                .neighbors_[static_cast<std::size_t>(other_edge)] =
                static_cast<std::int32_t>(cell_index);
            found->second = {-1, -1};  // 一条边最多两个单元
        }
    }
}

std::optional<std::uint32_t> NavMesh::findTriangle(const glm::vec2& point) const {
    for (std::size_t index = 0; index < cells_.size(); ++index) {
        if (pointInConvexPolygon(point, cells_[index].vertices_)) {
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
        const Cell& cell = cells_[index];
        for (std::size_t edge = 0; edge < cell.vertices_.size(); ++edge) {
            const float distance =
                distanceToSegment(point, cell.vertices_[edge],
                                  cell.vertices_[(edge + 1) % cell.vertices_.size()]);
            if (distance < best_distance) {
                best_distance = distance;
                best = static_cast<std::uint32_t>(index);
            }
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

    const glm::vec2 goal_centroid = centroid(cells_[goal].vertices_);
    const auto heuristic = [&](std::uint32_t cell) {
        return glm::length(centroid(cells_[cell].vertices_) - goal_centroid);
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
            const float step = glm::length(centroid(cells_[next].vertices_) -
                                           centroid(cell.vertices_));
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
    const std::vector<std::uint32_t> cells = findTrianglePath(*start_cell, *end_cell);
    if (cells.empty()) {
        return {};
    }

    // 门户 = 相邻单元的共享边；统一为行进方向（left/right）
    struct Portal {
        glm::vec2 left_;
        glm::vec2 right_;
    };
    std::vector<Portal> portals;
    portals.reserve(cells.size() - 1);
    for (std::size_t i = 0; i + 1 < cells.size(); ++i) {
        const Cell& current = cells_[cells[i]];
        const Cell& next = cells_[cells[i + 1]];
        int shared_edge = -1;
        for (std::size_t edge = 0; edge < current.neighbors_.size(); ++edge) {
            if (current.neighbors_[edge] == static_cast<std::int32_t>(cells[i + 1])) {
                shared_edge = static_cast<int>(edge);
                break;
            }
        }
        if (shared_edge < 0) {
            return {start, end};  // 邻接异常：退化为直线
        }
        const auto edge_index = static_cast<std::size_t>(shared_edge);
        const glm::vec2& from = current.vertices_[edge_index];
        const glm::vec2& to =
            current.vertices_[(edge_index + 1) % current.vertices_.size()];
        const glm::vec2 direction = centroid(next.vertices_) - centroid(current.vertices_);
        glm::vec2 left = from;
        glm::vec2 right = to;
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

    // 视线拉直：A* 的单元序列可能呈阶梯状；对线段采样检查是否始终在网格内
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
        while (farthest > current + 1 &&
               !segmentInside(cleaned[current], cleaned[farthest])) {
            --farthest;
        }
        simplified.push_back(cleaned[farthest]);
        current = farthest;
    }
    return simplified;
}

} // namespace nav_mesh
