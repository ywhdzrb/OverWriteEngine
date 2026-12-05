// 级联阴影数学实现。

#include "ow/gfx/shadow_cascade.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace ow::gfx {

namespace {
// 级联光空间半径量化步长（世界单位）：向上取整到 0.5 的倍数。
// 半径随相机/角点连续微变会导致正交尺度与阴影纹素尺寸抖动，
// 量化后相邻帧只要不跨步长边界，投影尺度完全一致。
constexpr float kCascadeRadiusQuantum = 0.5f;

float quantizeCascadeRadius(float radius) {
    return std::ceil(radius / kCascadeRadiusQuantum) * kCascadeRadiusQuantum;
}
} // namespace


std::vector<float> computeCascadeSplits(float near_plane, float far_plane, std::size_t count,
                                        float lambda) {
    std::vector<float> splits;
    if (count == 0) {
        return splits;
    }
    const float near_clamped = std::max(near_plane, 1e-4f);
    const float far_clamped = std::max(far_plane, near_clamped + 1e-3f);
    const float ratio = far_clamped / near_clamped;
    const float blend = std::clamp(lambda, 0.0f, 1.0f);
    splits.reserve(count);
    for (std::size_t i = 1; i <= count; ++i) {
        const float fraction = static_cast<float>(i) / static_cast<float>(count);
        const float logarithmic = near_clamped * std::pow(ratio, fraction);
        const float linear = near_clamped + (far_clamped - near_clamped) * fraction;
        splits.push_back(blend * logarithmic + (1.0f - blend) * linear);
    }
    splits.back() = far_clamped;
    return splits;
}

FrustumCorners computeFrustumCorners(const glm::vec3& eye, const glm::vec3& forward,
                                     const glm::vec3& up, float fov_y_radians, float aspect,
                                     float near_distance, float far_distance) noexcept {
    FrustumCorners result;
    const glm::vec3 front = glm::normalize(forward);
    glm::vec3 right = glm::cross(front, up);
    if (glm::length(right) < 1e-6f) {
        right = glm::vec3(1.0f, 0.0f, 0.0f);
    }
    right = glm::normalize(right);
    const glm::vec3 true_up = glm::cross(right, front);

    const float tan_half = std::tan(fov_y_radians * 0.5f);
    const float near_h = near_distance * tan_half;
    const float near_w = near_h * aspect;
    const float far_h = far_distance * tan_half;
    const float far_w = far_h * aspect;

    const glm::vec3 near_center = eye + front * near_distance;
    const glm::vec3 far_center = eye + front * far_distance;
    result.corners_[0] = near_center - right * near_w + true_up * near_h;  // 左上
    result.corners_[1] = near_center + right * near_w + true_up * near_h;  // 右上
    result.corners_[2] = near_center + right * near_w - true_up * near_h;  // 右下
    result.corners_[3] = near_center - right * near_w - true_up * near_h;  // 左下
    result.corners_[4] = far_center - right * far_w + true_up * far_h;
    result.corners_[5] = far_center + right * far_w + true_up * far_h;
    result.corners_[6] = far_center + right * far_w - true_up * far_h;
    result.corners_[7] = far_center - right * far_w - true_up * far_h;
    return result;
}

void computeCornersBounds(const FrustumCorners& corners, glm::vec3& center,
                          float& radius) noexcept {
    glm::vec3 sum(0.0f);
    for (const glm::vec3& corner : corners.corners_) {
        sum += corner;
    }
    center = sum / 8.0f;
    radius = 0.0f;
    for (const glm::vec3& corner : corners.corners_) {
        radius = std::max(radius, glm::length(corner - center));
    }
    // 极小值保护：退化的级联（near≈far）也保持可渲染的盒体
    radius = std::max(radius, 0.05f);
}

glm::mat4 snapLightViewToTexels(const glm::mat4& light_view, const glm::vec3& world_center,
                                float radius, std::uint32_t resolution) noexcept {
    if (resolution == 0 || !(radius > 0.0f)) {
        return light_view;
    }
    const float texel_world = 2.0f * radius / static_cast<float>(resolution);
    if (!(texel_world > 0.0f)) {
        return light_view;
    }
    const glm::vec3 center_light = glm::vec3(light_view * glm::vec4(world_center, 1.0f));
    const float snapped_x = std::floor(center_light.x / texel_world) * texel_world;
    const float snapped_y = std::floor(center_light.y / texel_world) * texel_world;
    // 对齐平移只作用于光空间 x/y；z（深度方向）保持不变
    const glm::vec3 delta(snapped_x - center_light.x, snapped_y - center_light.y, 0.0f);
    return glm::translate(glm::mat4(1.0f), -delta) * light_view;
}

glm::mat4 makeLightOrthoSnapped(const FrustumCorners& corners, const glm::vec3& light_dir,
                                std::uint32_t resolution) noexcept {
    glm::vec3 center(0.0f);
    float radius = 0.0f;
    computeCornersBounds(corners, center, radius);
    radius = quantizeCascadeRadius(radius);  // 稳定纹素尺寸（向上取整保证覆盖角点）
    const glm::vec3 light = glm::normalize(light_dir);
    const glm::vec3 up = std::abs(glm::dot(light, glm::vec3(0.0f, 1.0f, 0.0f))) > 0.99f
                             ? glm::vec3(0.0f, 0.0f, 1.0f)
                             : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::mat4 view = glm::lookAt(center + light * (radius * 2.0f), center, up);
    const glm::mat4 snapped_view = snapLightViewToTexels(view, center, radius, resolution);
    const glm::mat4 projection =
        glm::ortho(-radius, radius, -radius, radius, 0.05f, radius * 4.0f);
    return projection * snapped_view;
}

glm::mat4 makeLightOrtho(const FrustumCorners& corners, const glm::vec3& light_dir) noexcept {
    glm::vec3 center(0.0f);
    float radius = 0.0f;
    computeCornersBounds(corners, center, radius);
    radius = quantizeCascadeRadius(radius);  // 与 snapped 版本一致

    const glm::vec3 light = glm::normalize(light_dir);
    // 光源方向接近竖直时换 up，避免 lookAt 退化
    const glm::vec3 up = std::abs(glm::dot(light, glm::vec3(0.0f, 1.0f, 0.0f))) > 0.99f
                             ? glm::vec3(0.0f, 0.0f, 1.0f)
                             : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::mat4 view = glm::lookAt(center + light * (radius * 2.0f), center, up);
    const glm::mat4 projection =
        glm::ortho(-radius, radius, -radius, radius, 0.05f, radius * 4.0f);
    return projection * view;
}

} // namespace ow::gfx
