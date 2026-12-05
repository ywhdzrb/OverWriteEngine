// gizmo 数学实现：射线构造、轴投影、平面交点、父空间换算。

#include "ow/editor/gizmo_math.hpp"

#include <algorithm>
#include <glm/gtc/constants.hpp>
#include <cmath>
#include <limits>

namespace ow::editor {

Ray screenRay(const glm::mat4& inverse_view_projection, float ndc_x, float ndc_y) noexcept {
    glm::vec4 near_point = inverse_view_projection * glm::vec4(ndc_x, ndc_y, 0.0f, 1.0f);
    glm::vec4 far_point = inverse_view_projection * glm::vec4(ndc_x, ndc_y, 1.0f, 1.0f);
    if (std::abs(near_point.w) < 1e-8f || std::abs(far_point.w) < 1e-8f) {
        return Ray{};
    }
    near_point /= near_point.w;
    far_point /= far_point.w;
    Ray ray;
    ray.origin_ = glm::vec3(near_point);
    const glm::vec3 direction = glm::vec3(far_point) - ray.origin_;
    const float length = glm::length(direction);
    ray.direction_ = length > 1e-8f ? direction / length : glm::vec3(0.0f, 0.0f, -1.0f);
    return ray;
}

bool rayClosestPointOnAxis(const Ray& ray, const glm::vec3& axis_origin,
                           const glm::vec3& axis_direction, float& out_t) noexcept {
    const glm::vec3 axis = glm::normalize(axis_direction);
    const glm::vec3 w0 = ray.origin_ - axis_origin;
    const float a = glm::dot(ray.direction_, ray.direction_);
    const float b = glm::dot(ray.direction_, axis);
    const float c = glm::dot(axis, axis);
    const float d = glm::dot(ray.direction_, w0);
    const float e = glm::dot(axis, w0);
    const float denominator = a * c - b * b;
    if (std::abs(denominator) < 1e-6f) {
        return false;
    }
    out_t = (a * e - b * d) / denominator;
    return true;
}

bool rayPlaneIntersection(const Ray& ray, const glm::vec3& plane_normal,
                          const glm::vec3& plane_point, glm::vec3& out_point) noexcept {
    const float denominator = glm::dot(plane_normal, ray.direction_);
    if (std::abs(denominator) < 1e-6f) {
        return false;
    }
    const float t = glm::dot(plane_normal, plane_point - ray.origin_) / denominator;
    if (t < 0.0f) {
        return false;
    }
    out_point = ray.origin_ + ray.direction_ * t;
    return true;
}

float axisDragDelta(const Ray& start_ray, const Ray& current_ray,
                    const glm::vec3& axis_origin, const glm::vec3& axis_direction) noexcept {
    float start_t = 0.0f;
    float current_t = 0.0f;
    if (!rayClosestPointOnAxis(start_ray, axis_origin, axis_direction, start_t) ||
        !rayClosestPointOnAxis(current_ray, axis_origin, axis_direction, current_t)) {
        return 0.0f;
    }
    return current_t - start_t;
}

glm::vec3 worldDeltaToLocal(const glm::mat4& parent_world,
                            const glm::vec3& world_delta) noexcept {
    const glm::mat3 basis(parent_world);
    const glm::mat3 inverse_basis = glm::inverse(basis);
    return inverse_basis * world_delta;
}

glm::vec3 worldPositionToLocal(const glm::mat4& parent_world,
                               const glm::vec3& world_position) noexcept {
    const glm::vec4 local = glm::inverse(parent_world) * glm::vec4(world_position, 1.0f);
    return glm::vec3(local);
}

glm::vec3 localPositionToWorld(const glm::mat4& parent_world,
                               const glm::vec3& local_position) noexcept {
    const glm::vec4 world = parent_world * glm::vec4(local_position, 1.0f);
    return glm::vec3(world);
}

bool projectToViewport(const glm::mat4& view_projection, const glm::vec3& world_position,
                       glm::vec2 viewport_size, glm::vec2& out_screen) noexcept {
    const glm::vec4 clip = view_projection * glm::vec4(world_position, 1.0f);
    if (clip.w <= 1e-6f) {
        return false;
    }
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    if (ndc.x < -1.5f || ndc.x > 1.5f || ndc.y < -1.5f || ndc.y > 1.5f) {
        return false;
    }
    // GLM NDC y 向上，屏幕 y 向下
    out_screen.x = (ndc.x * 0.5f + 0.5f) * viewport_size.x;
    out_screen.y = (1.0f - (ndc.y * 0.5f + 0.5f)) * viewport_size.y;
    return true;
}

float distanceToSegment(const glm::vec2& point, const glm::vec2& a,
                        const glm::vec2& b) noexcept {
    const glm::vec2 ab = b - a;
    const float length_squared = glm::dot(ab, ab);
    if (length_squared < 1e-8f) {
        return glm::length(point - a);
    }
    const float t = std::clamp(glm::dot(point - a, ab) / length_squared, 0.0f, 1.0f);
    return glm::length(point - (a + ab * t));
}

int pickAxis(const glm::vec2& mouse, const glm::vec2& origin,
             const std::array<glm::vec2, 3>& axis_ends, float threshold_pixels) noexcept {
    int best_axis = -1;
    float best_distance = threshold_pixels;
    for (int axis = 0; axis < 3; ++axis) {
        const float distance = distanceToSegment(mouse, origin, axis_ends[axis]);
        if (distance < best_distance) {
            best_distance = distance;
            best_axis = axis;
        }
    }
    return best_axis;
}

float rotationAngleOnAxis(const glm::vec3& axis, const glm::vec3& pivot,
                          const glm::vec3& start_point, const glm::vec3& current_point) noexcept {
    const float axis_length = glm::length(axis);
    if (axis_length < 1e-6f) {
        return 0.0f;
    }
    const glm::vec3 normal = axis / axis_length;
    // 投影到垂直于轴的平面：去掉沿轴分量
    const glm::vec3 start_plane =
        (start_point - pivot) - normal * glm::dot(start_point - pivot, normal);
    const glm::vec3 current_plane =
        (current_point - pivot) - normal * glm::dot(current_point - pivot, normal);
    const float start_length = glm::length(start_plane);
    const float current_length = glm::length(current_plane);
    if (start_length < 1e-5f || current_length < 1e-5f) {
        return 0.0f;
    }
    const glm::vec3 from = start_plane / start_length;
    const glm::vec3 to = current_plane / current_length;
    float angle = std::acos(glm::clamp(glm::dot(from, to), -1.0f, 1.0f));
    // 右手定则：from × to 与轴同向时为正角
    if (glm::dot(glm::cross(from, to), normal) < 0.0f) {
        angle = -angle;
    }
    return angle;
}

float distanceToRotationRing(const glm::vec2& mouse, const glm::mat4& view_projection,
                             const glm::vec3& center, const glm::vec3& axis, float radius,
                             glm::vec2 viewport_size, int segments) noexcept {
    if (segments < 3 || radius <= 0.0f) {
        return std::numeric_limits<float>::infinity();
    }
    const float axis_length = glm::length(axis);
    if (axis_length < 1e-6f) {
        return std::numeric_limits<float>::infinity();
    }
    const glm::vec3 normal = axis / axis_length;
    // 选一个与轴不平行的参考向量，构造圆环平面内的正交基
    const glm::vec3 reference =
        std::abs(normal.y) > 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 tangent = glm::normalize(glm::cross(reference, normal));
    const glm::vec3 bitangent = glm::cross(normal, tangent);
    float best = std::numeric_limits<float>::infinity();
    glm::vec2 previous_screen{0.0f};
    bool previous_valid = false;
    for (int index = 0; index <= segments; ++index) {
        const float angle = glm::two_pi<float>() * static_cast<float>(index) /
                            static_cast<float>(segments);
        const glm::vec3 point =
            center + (tangent * std::cos(angle) + bitangent * std::sin(angle)) * radius;
        glm::vec2 screen{0.0f};
        if (!projectToViewport(view_projection, point, viewport_size, screen)) {
            previous_valid = false;
            continue;
        }
        if (previous_valid) {
            best = std::min(best, distanceToSegment(mouse, previous_screen, screen));
        }
        previous_screen = screen;
        previous_valid = true;
    }
    return best;
}

float scaleFactorAlongAxis(float drag_delta, float reference_length) noexcept {
    if (reference_length < 1e-5f) {
        return 1.0f;
    }
    // 拖拽超过手柄长度两倍时仍允许继续放大，但缩放不为负
    return std::max(0.01f, 1.0f + drag_delta / reference_length);
}

} // namespace ow::editor
