// 视锥实现：平面提取与包围球测试。

#include "ow/gfx/frustum.hpp"

#include <cmath>

namespace ow::gfx {
namespace {

glm::vec4 normalizePlane(const glm::vec4& plane) noexcept {
    const float length = glm::length(glm::vec3(plane));
    return length > 1e-8f ? plane / length : plane;
}

} // namespace

Frustum Frustum::fromMatrix(const glm::mat4& view_projection) noexcept {
    // glm 列主序：行 i = (m[0][i], m[1][i], m[2][i], m[3][i])
    const glm::vec4 row0(view_projection[0][0], view_projection[1][0], view_projection[2][0],
                         view_projection[3][0]);
    const glm::vec4 row1(view_projection[0][1], view_projection[1][1], view_projection[2][1],
                         view_projection[3][1]);
    const glm::vec4 row2(view_projection[0][2], view_projection[1][2], view_projection[2][2],
                         view_projection[3][2]);
    const glm::vec4 row3(view_projection[0][3], view_projection[1][3], view_projection[2][3],
                         view_projection[3][3]);

    Frustum frustum;
    frustum.planes_[0] = normalizePlane(row3 + row0);  // left
    frustum.planes_[1] = normalizePlane(row3 - row0);  // right
    frustum.planes_[2] = normalizePlane(row3 + row1);  // bottom
    frustum.planes_[3] = normalizePlane(row3 - row1);  // top
    // Vulkan 深度 0..1：near 平面 z >= 0 为 row2，far 为 z <= w 即 row3 - row2
    frustum.planes_[4] = normalizePlane(row2);
    frustum.planes_[5] = normalizePlane(row3 - row2);
    return frustum;
}

bool Frustum::intersectsSphere(const glm::vec3& center, float radius) const noexcept {
    const float safe_radius = radius > 0.0f ? radius : 0.0f;
    for (const glm::vec4& plane : planes_) {
        if (glm::dot(glm::vec3(plane), center) + plane.w < -safe_radius) {
            return false;
        }
    }
    return true;
}

} // namespace ow::gfx
