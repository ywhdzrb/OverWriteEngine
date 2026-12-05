// 视锥：从视图投影矩阵提取 6 个平面，做包围球可见性测试。
// 约定：Vulkan 深度 0..1（GLM_FORCE_DEPTH_ZERO_TO_ONE）；右手系。
// 平面法线统一归一化，点积 + 半径判断可避免除法。
// 用途：主相机与阴影级联的物体剔除；纯数学，不依赖 GPU。

#pragma once

#include <array>

#include <glm/glm.hpp>

namespace ow::gfx {

struct Frustum {
    // 顺序：left, right, bottom, top, near, far；平面方程 dot(n, p) + d >= 0 为内部
    std::array<glm::vec4, 6> planes_{};

    // 从视图投影矩阵提取（Gribb-Hartmann；near 用 row2 适配 0..1 深度）
    [[nodiscard]] static Frustum fromMatrix(const glm::mat4& view_projection) noexcept;

    // 包围球是否与视锥相交（含边界）；半径负数按 0 处理
    [[nodiscard]] bool intersectsSphere(const glm::vec3& center, float radius) const noexcept;
};

} // namespace ow::gfx
