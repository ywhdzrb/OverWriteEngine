// 形态键通道辅助：Mesh/SkinnedMesh 共用的分组归一化与通道内权重插值。
// 设计：
//   - MorphTarget::channel_ < 0 的独立目标各占一个通道；>= 0 的同值目标
//     归入同一通道（FBX morpher 多 keyframe 通道）
//   - 通道内按 target_weight_ 升序；权重插值语义与 ufbx 一致，但超出权重轴
//     两端时夹到端点形状，避免负权重（ufbx 在外插时会给出 >1 的 effective）
// 线程安全：纯函数。

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "ow/gfx/mesh.hpp"

namespace ow::gfx::detail {

// 归一化通道；targets 必须已通过尺寸校验。保持通道首次出现的顺序。
void buildMorphChannels(std::span<const MorphTarget> targets,
                        std::vector<std::vector<std::uint32_t>>& channels);

// 把通道权重展开为每个 target 的有效权重（effective 先清零）。
// channel_weights 少于通道数时，缺省通道按 0 处理。
void computeMorphChannelWeights(std::span<const MorphTarget> targets,
                                const std::vector<std::vector<std::uint32_t>>& channels,
                                std::span<const float> channel_weights,
                                std::span<float> effective);

} // namespace ow::gfx::detail
