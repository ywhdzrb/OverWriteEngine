// 级联阴影数学：分割距离、视锥角点、光源正交矩阵（纯 CPU，可单测）。
// 约定：相机 forward 为单位向量，深度 0..1，光源方向为"指向太阳"的单位向量。

#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace ow::gfx {

// 级联分割：lambda=1 纯对数、0 纯线性；返回 count 个距离（末项 = far_plane）
[[nodiscard]] std::vector<float> computeCascadeSplits(float near_plane, float far_plane,
                                                      std::size_t count,
                                                      float lambda = 0.75f);

struct FrustumCorners {
    // 前 4 个为 near 面四角，后 4 个为 far 面四角（顺序：左上、右上、右下、左下）
    std::array<glm::vec3, 8> corners_{};
};

// 由相机参数构造视锥角点（世界空间）
[[nodiscard]] FrustumCorners computeFrustumCorners(const glm::vec3& eye,
                                                   const glm::vec3& forward,
                                                   const glm::vec3& up,
                                                   float fov_y_radians, float aspect,
                                                   float near_distance,
                                                   float far_distance) noexcept;

// 角点包围球 + 光源方向 → 正交光源矩阵（proj * view）
[[nodiscard]] glm::mat4 makeLightOrtho(const FrustumCorners& corners,
                                       const glm::vec3& light_dir) noexcept;

// 角点包围球中心/半径（部分平台需要查询，供调试与测试）
void computeCornersBounds(const FrustumCorners& corners, glm::vec3& center,
                          float& radius) noexcept;

} // namespace ow::gfx
