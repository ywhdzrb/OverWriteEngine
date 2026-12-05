// Lumen 时间累积数学验证（纯 CPU）：
// 重投影（静止相机 → UV 不变；平移 → UV 偏移方向正确）、累积混合、历史钳制。
// 运行方式：ctest --test-dir build -R test_gi_temporal --output-on-failure

#include <cmath>
#include <cstdio>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/gi_temporal.hpp"

namespace {
int g_failures = 0;
void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}
} // namespace

int main() {
    using namespace ow;

    // 相机：位置 +Z 看向原点（与引擎约定一致）
    const glm::mat4 projection = glm::perspective(glm::radians(45.0f), 1.0f, 0.1f, 100.0f);
    const glm::mat4 static_vp = projection * glm::lookAt(glm::vec3(0.0f, 0.0f, 3.0f),
                                                         glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    // 静止相机：中心 UV 重投影到自身
    {
        glm::vec2 reprojected{};
        float depth = 0.5f;
        const bool inside =
            gfx::reprojectUv(static_vp, static_vp, {0.5f, 0.5f}, reprojected, &depth);
        std::printf("[INFO] 静止重投影 uv=(%.4f, %.4f) inside=%d\n", reprojected.x,
                    reprojected.y, static_cast<int>(inside));
        check(inside && std::abs(reprojected.x - 0.5f) < 1e-3f &&
                  std::abs(reprojected.y - 0.5f) < 1e-3f,
              "静止相机重投影 UV 不变");
    }
    // 相机向右平移：当前像素对应的世界点，在上一帧中应偏左（UV 减小）
    {
        const glm::mat4 moved_vp =
            projection * glm::lookAt(glm::vec3(0.05f, 0.0f, 3.0f), glm::vec3(0.05f, 0.0f, 0.0f),
                                     glm::vec3(0.0f, 1.0f, 0.0f));
        glm::vec2 reprojected{};
        float depth = 0.9f;
        const bool inside =
            gfx::reprojectUv(moved_vp, static_vp, {0.5f, 0.5f}, reprojected, &depth);
        std::printf("[INFO] 右移重投影 uv=(%.4f, %.4f) inside=%d\n", reprojected.x,
                    reprojected.y, static_cast<int>(inside));
        // 当前相机右移：屏幕中心的世界点在上一帧中偏右（uv.x > 0.5）
        check(inside && reprojected.x > 0.5f + 1e-3f, "相机右移：当前中心在上一帧偏右");
    }
    // 累积混合
    {
        const glm::vec3 history{1.0f, 0.0f, 0.0f};
        const glm::vec3 current{0.0f, 1.0f, 0.0f};
        const glm::vec3 half = gfx::accumulateGi(history, current, 0.5f);
        check(std::abs(half.x - 0.5f) < 1e-5f && std::abs(half.y - 0.5f) < 1e-5f,
              "alpha=0.5 混合历史与当前");
        const glm::vec3 only_current = gfx::accumulateGi(history, current, 1.0f);
        check(std::abs(only_current.y - 1.0f) < 1e-5f && std::abs(only_current.x) < 1e-5f,
              "alpha=1 完全采用当前");
        const glm::vec3 only_history = gfx::accumulateGi(history, current, 0.0f);
        check(std::abs(only_history.x - 1.0f) < 1e-5f && std::abs(only_history.y) < 1e-5f,
              "alpha=0 完全采用历史");
    }
    // 历史钳制
    {
        const glm::vec3 history{10.0f, 0.0f, 0.0f};
        const glm::vec3 current{1.0f, 1.0f, 1.0f};
        const glm::vec3 clamped = gfx::clampGiHistory(history, current, 0.5f);
        std::printf("[INFO] 钳制结果=(%.2f, %.2f, %.2f)\n", clamped.x, clamped.y, clamped.z);
        check(std::abs(clamped.x - 1.5f) < 1e-5f && std::abs(clamped.y - 0.5f) < 1e-5f,
              "历史钳制到 current ± max_delta");
    }

    if (g_failures == 0) {
        std::printf("[OK] gi_temporal 全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
