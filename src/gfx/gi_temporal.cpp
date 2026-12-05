// 时间累积数学实现。

#include "ow/gfx/gi_temporal.hpp"

#include <algorithm>
#include <cmath>

namespace ow::gfx {

bool reprojectUv(const glm::mat4& current_view_projection,
                 const glm::mat4& previous_view_projection, const glm::vec2& current_uv,
                 glm::vec2& out_previous_uv, float* out_depth) {
    // 当前 UV → NDC（Vulkan 深度 0..1；NDC xy -1..1）
    const glm::vec3 ndc{current_uv.x * 2.0f - 1.0f, current_uv.y * 2.0f - 1.0f, 0.0f};
    // 需要深度才能反投影；调用方提供当前 NDC 深度时用齐次反投影。
    // 简化接口：假设调用者传入的 current_uv 已对应一个已知深度（0.5）？不。
    // 完整实现需要像素深度：用 current_view_projection 的逆矩阵反投影
    // 一个假设深度（由调用方通过 out_depth 传入）。
    const float depth = out_depth != nullptr ? *out_depth : 0.5f;
    const glm::mat4 inv_current = glm::inverse(current_view_projection);
    const glm::vec4 world = inv_current * glm::vec4(ndc.x, ndc.y, depth, 1.0f);
    const glm::vec4 previous_clip = previous_view_projection * (world / world.w);
    if (previous_clip.w <= 0.0f) {
        return false;
    }
    const glm::vec3 previous_ndc = glm::vec3(previous_clip) / previous_clip.w;
    out_previous_uv = {previous_ndc.x * 0.5f + 0.5f, previous_ndc.y * 0.5f + 0.5f};
    return out_previous_uv.x >= 0.0f && out_previous_uv.x <= 1.0f &&
           out_previous_uv.y >= 0.0f && out_previous_uv.y <= 1.0f;
}

glm::vec3 accumulateGi(const glm::vec3& history, const glm::vec3& current, float alpha) {
    const float clamped_alpha = std::clamp(alpha, 0.0f, 1.0f);
    return history * (1.0f - clamped_alpha) + current * clamped_alpha;
}

glm::vec3 clampGiHistory(const glm::vec3& history, const glm::vec3& current, float max_delta) {
    const float delta = std::max(max_delta, 0.0f);
    return glm::clamp(history, current - glm::vec3(delta), current + glm::vec3(delta));
}

} // namespace ow::gfx
