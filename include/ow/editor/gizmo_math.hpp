// 编辑器 gizmo 数学：屏幕射线、轴投影、平面交点、父空间换算（纯逻辑，可单测）。
// 约定：NDC 为 Vulkan 约定（x/y ∈ [-1,1]，y 向下；深度 0..1），与引擎相机一致。
// 用途：editor_demo 的平移拖拽（平面拖拽 + 轴向投影）与单元测试。

#pragma once

#include <array>

#include <glm/glm.hpp>

namespace ow::editor {

struct Ray {
    glm::vec3 origin_{0.0f};
    glm::vec3 direction_{0.0f, 0.0f, -1.0f};  // 单位向量
};

// 屏幕 NDC → 世界射线（inverse_view_projection = inverse(projection * view)）
[[nodiscard]] Ray screenRay(const glm::mat4& inverse_view_projection, float ndc_x,
                            float ndc_y) noexcept;

// 射线与无限直线（axis_origin + t * axis_direction）的最近点参数。
// 射线与轴平行时返回 false。
[[nodiscard]] bool rayClosestPointOnAxis(const Ray& ray, const glm::vec3& axis_origin,
                                         const glm::vec3& axis_direction,
                                         float& out_t) noexcept;

// 射线与平面交点；平面背面或平行时返回 false
[[nodiscard]] bool rayPlaneIntersection(const Ray& ray, const glm::vec3& plane_normal,
                                        const glm::vec3& plane_point,
                                        glm::vec3& out_point) noexcept;

// 沿轴的拖拽位移：两次射线的轴参数差；任一射线无法投影时返回 0
[[nodiscard]] float axisDragDelta(const Ray& start_ray, const Ray& current_ray,
                                  const glm::vec3& axis_origin,
                                  const glm::vec3& axis_direction) noexcept;

// 世界空间位移 → 父空间局部位移（忽略父链平移，换算旋转与缩放）
[[nodiscard]] glm::vec3 worldDeltaToLocal(const glm::mat4& parent_world,
                                          const glm::vec3& world_delta) noexcept;

// 世界坐标 ↔ 父空间局部坐标
[[nodiscard]] glm::vec3 worldPositionToLocal(const glm::mat4& parent_world,
                                             const glm::vec3& world_position) noexcept;
[[nodiscard]] glm::vec3 localPositionToWorld(const glm::mat4& parent_world,
                                             const glm::vec3& local_position) noexcept;

// 世界坐标 → 视口像素坐标（左上原点）；点在相机后方返回 false
[[nodiscard]] bool projectToViewport(const glm::mat4& view_projection,
                                     const glm::vec3& world_position,
                                     glm::vec2 viewport_size,
                                     glm::vec2& out_screen) noexcept;

// 二维点到线段的最短距离
[[nodiscard]] float distanceToSegment(const glm::vec2& point, const glm::vec2& a,
                                      const glm::vec2& b) noexcept;

// 轴选择：鼠标到三根轴屏幕线段（origin → axis_ends[i]）的距离，
// 返回最近且小于阈值的轴索引（0=X,1=Y,2=Z），否则 -1
[[nodiscard]] int pickAxis(const glm::vec2& mouse, const glm::vec2& origin,
                           const std::array<glm::vec2, 3>& axis_ends,
                           float threshold_pixels) noexcept;

} // namespace ow::editor
