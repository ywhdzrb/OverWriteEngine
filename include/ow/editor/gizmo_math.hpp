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

// 绕轴拖拽的旋转角（弧度，右手系正方向）：
// 起点与当前点分别投影到「过 pivot、法线 = axis」的平面，返回两点绕轴的有向夹角。
// 任一点与轴的投影长度过小时返回 0。
[[nodiscard]] float rotationAngleOnAxis(const glm::vec3& axis, const glm::vec3& pivot,
                                        const glm::vec3& start_point,
                                        const glm::vec3& current_point) noexcept;

// 鼠标到旋转圆环屏幕折线的最近距离（像素）。
// 圆环位于过 center、法线 = axis 的平面，世界半径 radius；按 segments 段采样后
// 投影到视口，返回鼠标到折线的最短距离。采样点全部在相机后方时返回 +inf。
[[nodiscard]] float distanceToRotationRing(const glm::vec2& mouse,
                                           const glm::mat4& view_projection,
                                           const glm::vec3& center, const glm::vec3& axis,
                                           float radius, glm::vec2 viewport_size,
                                           int segments = 64) noexcept;

// 缩放：沿轴拖拽的世界位移换算为缩放因子（1 = 不变）。
// reference_length 为轴手柄的世界长度；结果下限 0.01，reference 过小时返回 1。
[[nodiscard]] float scaleFactorAlongAxis(float drag_delta, float reference_length) noexcept;

} // namespace ow::editor
