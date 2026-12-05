// gizmo 数学实现：射线构造、轴投影、平面交点、父空间换算。

#include "ow/editor/gizmo_math.hpp"

#include <cmath>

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

} // namespace ow::editor
