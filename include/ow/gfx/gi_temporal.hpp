// 全局光照时间累积（Lumen 风格）的数学组件：
//   - 重投影：当前帧像素 UV → 上一帧 UV（用两帧 view-projection）
//   - 累积：历史着色与当前着色按 alpha 混合（alpha = 1/(n+1) 指数累积）
//   - 钳制：历史超出当前值邻域时收敛到边界（抑制拖影）
// 说明：完整渲染链路需要 MRT/G-buffer（当前 forward 管线只能输出单颜色目标），
// 这些函数供后续接入；本文件是纯数学，可独立测试。
// 依赖：glm。

#pragma once

#include <glm/glm.hpp>

namespace ow::gfx {

// 当前帧 UV（0..1）重投影到上一帧 UV。
// current/previous 为各自帧的投影 × 视图矩阵；返回上一帧 UV，
// 若重投影点落在屏幕外（UV 越界）返回 false。
[[nodiscard]] bool reprojectUv(const glm::mat4& current_view_projection,
                               const glm::mat4& previous_view_projection,
                               const glm::vec2& current_uv, glm::vec2& out_previous_uv,
                               float* out_depth = nullptr);

// 时间累积：alpha = 1（完全当前）..0（完全历史）。
[[nodiscard]] glm::vec3 accumulateGi(const glm::vec3& history, const glm::vec3& current,
                                     float alpha);

// 历史钳制：把历史限制在 current ± max_delta 的盒内（抑制拖影）。
[[nodiscard]] glm::vec3 clampGiHistory(const glm::vec3& history, const glm::vec3& current,
                                       float max_delta);

} // namespace ow::gfx
