// 视锥剔除与级联阴影数学自检：包围球可见性、级联分割、角点与光源正交矩阵。
// 运行方式：ctest --test-dir build -R test_culling --output-on-failure

#include <ow/gfx/frustum.hpp>
#include <ow/gfx/shadow_cascade.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

bool near(const glm::vec3& a, const glm::vec3& b, float eps = 1e-3f) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}

} // namespace

int main() {
    using namespace ow::gfx;

    // 1. 透视视锥：相机在 (0,0,5) 看向原点
    {
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f),
                                           glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 projection =
            glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
        const Frustum frustum = Frustum::fromMatrix(projection * view);

        check(frustum.intersectsSphere(glm::vec3(0.0f), 0.1f), "相机前方物体可见");
        check(!frustum.intersectsSphere(glm::vec3(0.0f, 0.0f, 10.0f), 1.0f),
              "相机后方物体不可见");
        check(!frustum.intersectsSphere(glm::vec3(1000.0f, 0.0f, 0.0f), 1.0f),
              "侧面远处物体不可见");
        check(!frustum.intersectsSphere(glm::vec3(0.0f, 0.0f, 4.98f), 0.01f),
              "near 平面内的小球不可见");
        check(frustum.intersectsSphere(glm::vec3(0.0f, 0.0f, 4.98f), 0.2f),
              "半径覆盖 near 平面的球可见");
        check(!frustum.intersectsSphere(glm::vec3(0.0f, 0.0f, -200.0f), 1.0f),
              "far 之外物体不可见");
        check(frustum.intersectsSphere(glm::vec3(0.0f, 0.0f, -94.0f), 1.0f),
              "far 附近物体可见");
    }

    // 2. 正交视锥（阴影级联同款）
    {
        const glm::mat4 ortho = glm::ortho(-2.0f, 2.0f, -2.0f, 2.0f, 0.0f, 10.0f);
        const Frustum frustum = Frustum::fromMatrix(ortho);
        check(frustum.intersectsSphere(glm::vec3(0.0f, 0.0f, -5.0f), 0.1f), "正交盒内可见");
        check(!frustum.intersectsSphere(glm::vec3(3.0f, 0.0f, -5.0f), 0.1f), "正交盒侧面不可见");
        check(frustum.intersectsSphere(glm::vec3(2.5f, 0.0f, -5.0f), 0.6f),
              "半径覆盖正交盒边界可见");
        check(!frustum.intersectsSphere(glm::vec3(0.0f, 0.0f, -11.0f), 0.1f), "正交盒后方不可见");
    }

    // 3. 级联分割
    {
        const std::vector<float> splits = computeCascadeSplits(0.1f, 1000.0f, 4, 0.75f);
        check(splits.size() == 4, "四级级联");
        check(near(splits.back(), 1000.0f), "末级距离等于 far");
        bool increasing = true;
        for (std::size_t i = 1; i < splits.size(); ++i) {
            if (!(splits[i] > splits[i - 1])) {
                increasing = false;
            }
        }
        check(increasing, "级联距离严格递增");
        check(splits.front() > 0.1f && splits.front() < 100.0f, "首级在近远之间");

        const std::vector<float> linear = computeCascadeSplits(1.0f, 101.0f, 4, 0.0f);
        check(near(linear[0], 26.0f) && near(linear[1], 51.0f) && near(linear[2], 76.0f) &&
                  near(linear[3], 101.0f),
              "lambda=0 时线性分割");

        const std::vector<float> logarithmic = computeCascadeSplits(1.0f, 10000.0f, 2, 1.0f);
        check(near(logarithmic[0], 100.0f, 0.01f), "lambda=1 时对数分割");

        check(computeCascadeSplits(0.1f, 100.0f, 0, 0.5f).empty(), "零级联返回空");
    }

    // 4. 视锥角点：相机原点朝 -Z，fov 90，aspect 1
    {
        const FrustumCorners corners =
            computeFrustumCorners(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
                                  glm::vec3(0.0f, 1.0f, 0.0f), glm::radians(90.0f), 1.0f,
                                  1.0f, 10.0f);
        check(near(corners.corners_[0], glm::vec3(-1.0f, 1.0f, -1.0f)), "near 左上角");
        check(near(corners.corners_[1], glm::vec3(1.0f, 1.0f, -1.0f)), "near 右上角");
        check(near(corners.corners_[2], glm::vec3(1.0f, -1.0f, -1.0f)), "near 右下角");
        check(near(corners.corners_[3], glm::vec3(-1.0f, -1.0f, -1.0f)), "near 左下角");
        check(near(corners.corners_[6], glm::vec3(10.0f, -10.0f, -10.0f)), "far 右下角");

        glm::vec3 center(0.0f);
        float radius = 0.0f;
        computeCornersBounds(corners, center, radius);
        check(radius > 0.0f, "角点包围球半径有效");
        // 所有角点到中心的距离不超过半径
        bool bounded = true;
        for (const glm::vec3& corner : corners.corners_) {
            if (glm::length(corner - center) > radius + 1e-3f) {
                bounded = false;
            }
        }
        check(bounded, "包围球覆盖全部角点");
    }

    // 5. 光源正交矩阵：全部角点落在投影盒内（x/y ∈ [-1,1]，z ∈ [0,1]）
    {
        const FrustumCorners corners =
            computeFrustumCorners(glm::vec3(0.0f, 3.0f, 8.0f), glm::normalize(glm::vec3(0.0f, -0.2f, -1.0f)),
                                  glm::vec3(0.0f, 1.0f, 0.0f), glm::radians(60.0f), 16.0f / 9.0f,
                                  0.1f, 40.0f);

    // 级联半径量化：相近半径（不跨 0.5 步长）应得到相同的正交尺度
    {
        const auto make_corners = [](float radius) {
            FrustumCorners corners{};
            corners.corners_ = {glm::vec3(radius, 0.0f, 0.0f), glm::vec3(-radius, 0.0f, 0.0f),
                                glm::vec3(0.0f, radius, 0.0f), glm::vec3(0.0f, -radius, 0.0f),
                                glm::vec3(0.0f, 0.0f, radius), glm::vec3(0.0f, 0.0f, -radius),
                                glm::vec3(0.0f), glm::vec3(0.0f)};
            return corners;
        };
        const glm::mat4 a = makeLightOrtho(make_corners(10.1f), glm::vec3(0.3f, 0.9f, 0.2f));
        const glm::mat4 b = makeLightOrtho(make_corners(10.3f), glm::vec3(0.3f, 0.9f, 0.2f));
        const glm::mat4 c = makeLightOrtho(make_corners(10.6f), glm::vec3(0.3f, 0.9f, 0.2f));
        check(near(a[0][0], b[0][0]), "相近级联半径量化后正交尺度一致");
        check(!near(a[0][0], c[0][0]), "跨步长边界的半径得到不同尺度");
        // 量化必须向上取整：半径 10.1 的角点仍在光空间内
        const FrustumCorners corners = make_corners(10.1f);
        const glm::mat4 m = makeLightOrtho(corners, glm::vec3(0.3f, 0.9f, 0.2f));
        bool inside = true;
        for (const glm::vec3& corner : corners.corners_) {
            const glm::vec3 ndc = glm::vec3(m * glm::vec4(corner, 1.0f));
            if (std::abs(ndc.x) > 1.001f || std::abs(ndc.y) > 1.001f) {
                inside = false;
            }
        }
        check(inside, "量化后的光空间仍覆盖原角点");
    }

        const glm::mat4 light_vp = makeLightOrtho(corners, glm::vec3(0.3f, 0.9f, 0.2f));
        // 远距离相机（世界 x=600）的视锥仍应包含正前方物体（浮点精度回归）
        {
            const glm::mat4 far_view = glm::lookAt(glm::vec3(600.0f, 0.0f, 30.0f),
                                                   glm::vec3(600.0f, 0.0f, 0.0f),
                                                   glm::vec3(0.0f, 1.0f, 0.0f));
            glm::mat4 far_projection =
                glm::perspective(glm::radians(50.0f), 1.0f, 0.1f, 300.0f);
            far_projection[1][1] *= -1.0f;  // 与引擎相机一致（Vulkan Y 向下）
            const Frustum far_frustum =
                Frustum::fromMatrix(far_projection * far_view);
            check(far_frustum.intersectsSphere(glm::vec3(600.0f, 0.0f, 0.0f), 10.0f),
                  "远距离相机视锥包含正前方物体");
        }
        bool all_inside = true;
        for (const glm::vec3& corner : corners.corners_) {
            const glm::vec4 clip = light_vp * glm::vec4(corner, 1.0f);
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            if (!(ndc.x >= -1.01f && ndc.x <= 1.01f && ndc.y >= -1.01f && ndc.y <= 1.01f &&
                  ndc.z >= -0.01f && ndc.z <= 1.01f)) {
                all_inside = false;
            }
        }
        check(all_inside, "光源正交矩阵覆盖全部级联角点");
    }

    // 6. texel snapping：光空间中心对齐到纹素网格，且只平移不改旋转
    {
        const glm::vec3 center(0.123f, 0.456f, 0.0f);
        const float radius = 10.0f;
        constexpr std::uint32_t kResolution = 2048;
        const float texel = 2.0f * radius / static_cast<float>(kResolution);
        const glm::mat4 view = glm::lookAt(center + glm::vec3(0.0f, 20.0f, 0.0f), center,
                                           glm::vec3(0.0f, 0.0f, 1.0f));
        const glm::mat4 snapped = snapLightViewToTexels(view, center, radius, kResolution);
        const glm::vec3 snapped_center = glm::vec3(snapped * glm::vec4(center, 1.0f));
        const float qx = snapped_center.x / texel;
        const float qy = snapped_center.y / texel;
        check(near(qx, std::round(qx), 1e-3f), "光空间中心 x 对齐到纹素网格");
        check(near(qy, std::round(qy), 1e-3f), "光空间中心 y 对齐到纹素网格");
        bool rotation_preserved = true;
        for (int column = 0; column < 3; ++column) {
            for (int row = 0; row < 3; ++row) {
                if (!near(view[column][row], snapped[column][row], 1e-5f)) {
                    rotation_preserved = false;
                }
            }
        }
        check(rotation_preserved, "对齐只做平移不改旋转");
        check(near(snapped_center.z, glm::vec3(view * glm::vec4(center, 1.0f)).z, 1e-5f),
              "深度方向不受对齐影响");

        // 相机在纹素内微移：对齐后的量化格保持不变（阴影稳定）
        const float initial_qx = std::floor(snapped_center.x / texel);
        const float initial_qy = std::floor(snapped_center.y / texel);
        bool stable = true;
        for (const float fraction : {0.1f, 0.2f, 0.4f}) {
            const glm::vec3 moved = center + glm::vec3(fraction * texel, 0.0f, 0.0f);
            const glm::mat4 moved_view = glm::lookAt(moved + glm::vec3(0.0f, 20.0f, 0.0f),
                                                     moved, glm::vec3(0.0f, 0.0f, 1.0f));
            const glm::mat4 moved_snapped =
                snapLightViewToTexels(moved_view, moved, radius, kResolution);
            const glm::vec3 moved_center = glm::vec3(moved_snapped * glm::vec4(moved, 1.0f));
            if (std::floor(moved_center.x / texel) != initial_qx ||
                std::floor(moved_center.y / texel) != initial_qy) {
                stable = false;
            }
        }
        check(stable, "纹素内相机移动保持对齐格不变");
    }

    // 7. 对齐后的正交矩阵仍覆盖全部角点
    {
        const FrustumCorners corners =
            computeFrustumCorners(glm::vec3(0.0f, 3.0f, 8.0f),
                                  glm::normalize(glm::vec3(0.0f, -0.2f, -1.0f)),
                                  glm::vec3(0.0f, 1.0f, 0.0f), glm::radians(60.0f),
                                  16.0f / 9.0f, 0.1f, 40.0f);
        const glm::mat4 snapped = makeLightOrthoSnapped(corners, glm::vec3(0.3f, 0.9f, 0.2f),
                                                        2048);
        bool all_inside = true;
        for (const glm::vec3& corner : corners.corners_) {
            const glm::vec4 clip = snapped * glm::vec4(corner, 1.0f);
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            if (!(ndc.x >= -1.02f && ndc.x <= 1.02f && ndc.y >= -1.02f && ndc.y <= 1.02f &&
                  ndc.z >= -0.01f && ndc.z <= 1.01f)) {
                all_inside = false;
            }
        }
        check(all_inside, "对齐矩阵覆盖全部级联角点");

        // 对齐版与原版旋转一致（仅平移）
        const glm::mat4 original = makeLightOrtho(corners, glm::vec3(0.3f, 0.9f, 0.2f));
        bool same_rotation = true;
        for (int column = 0; column < 3; ++column) {
            for (int row = 0; row < 3; ++row) {
                if (!near(original[column][row], snapped[column][row], 1e-4f)) {
                    same_rotation = false;
                }
            }
        }
        check(same_rotation, "对齐版与原始版旋转一致");
    }

    // 8. 退化输入防护
    {
        const Frustum empty{};
        check(empty.intersectsSphere(glm::vec3(0.0f), 1.0f), "零平面视锥不误判剔除");
        const std::vector<float> degenerate = computeCascadeSplits(10.0f, 5.0f, 2, 0.5f);
        check(degenerate.size() == 2 && degenerate[1] > degenerate[0], "near>far 时仍单调");
        const FrustumCorners corners = computeFrustumCorners(
            glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f), 1.0f,
            1.0f, 0.1f, 0.1f);
        const glm::mat4 matrix = makeLightOrtho(corners, glm::vec3(0.0f, 1.0f, 0.0f));
        check(std::isfinite(matrix[0][0]), "退化级联矩阵有限");
    }

    if (g_failures == 0) {
        std::printf("[OK] culling 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
