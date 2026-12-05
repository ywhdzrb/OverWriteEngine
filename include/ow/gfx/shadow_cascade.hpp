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

// 光空间纹素对齐：把世界中心在光空间的 x/y 平移对齐到纹素网格（不改变旋转）。
// light_view 为 world → light 的视图矩阵；resolution 为级联贴图每边纹素数。
// resolution/radius/texel 非法时原样返回。
[[nodiscard]] glm::mat4 snapLightViewToTexels(const glm::mat4& light_view,
                                              const glm::vec3& world_center, float radius,
                                              std::uint32_t resolution) noexcept;

// 带纹素对齐的正交光源矩阵：消除相机移动时的阴影抖动。
[[nodiscard]] glm::mat4 makeLightOrthoSnapped(const FrustumCorners& corners,
                                              const glm::vec3& light_dir,
                                              std::uint32_t resolution) noexcept;

// 角点包围球中心/半径（部分平台需要查询，供调试与测试）
void computeCornersBounds(const FrustumCorners& corners, glm::vec3& center,
                          float& radius) noexcept;

} // namespace ow::gfx
