// FBX 形态键提取实现。

#include "fbx_morph.hpp"

#include <format>
#include <string>

#include <glm/glm.hpp>

namespace ow::gfx::detail {

namespace {

glm::vec3 toGlm(const ufbx_vec3& value) {
    return glm::vec3(static_cast<float>(value.x), static_cast<float>(value.y),
                     static_cast<float>(value.z));
}

} // namespace

std::vector<MorphTarget> readFbxMorphTargets(const ufbx_mesh* mesh,
                                             std::span<const std::uint32_t> logical_vertices,
                                             const ufbx_matrix& world) {
    std::vector<MorphTarget> targets;
    if (mesh == nullptr || logical_vertices.empty()) {
        return targets;
    }
    for (std::size_t deformer_index = 0; deformer_index < mesh->blend_deformers.count;
         ++deformer_index) {
        const ufbx_blend_deformer* deformer = mesh->blend_deformers.data[deformer_index];
        for (std::size_t channel_index = 0; channel_index < deformer->channels.count;
             ++channel_index) {
            const ufbx_blend_channel* channel = deformer->channels.data[channel_index];
            if (channel->keyframes.count == 0) {
                continue;
            }
            // 引擎的 MorphTarget 是单形状线性叠加，多 keyframe 通道取目标权重
            // 最高的形状（Blender 常规导出每个通道只有一个 keyframe）
            const ufbx_blend_keyframe* best = &channel->keyframes.data[0];
            for (std::size_t k = 1; k < channel->keyframes.count; ++k) {
                if (channel->keyframes.data[k].target_weight > best->target_weight) {
                    best = &channel->keyframes.data[k];
                }
            }
            const ufbx_blend_shape* shape = best->shape;
            if (shape == nullptr || shape->num_offsets == 0) {
                continue;
            }
            MorphTarget target;
            target.name_ = channel->name.data != nullptr
                               ? std::string(channel->name.data, channel->name.length)
                               : std::format("morph{}", targets.size());
            target.position_deltas_.assign(logical_vertices.size(), glm::vec3(0.0f));
            target.normal_deltas_.assign(logical_vertices.size(), glm::vec3(0.0f));
            bool has_offsets = false;
            for (std::size_t i = 0; i < logical_vertices.size(); ++i) {
                const std::uint32_t vertex = logical_vertices[i];
                if (vertex >= mesh->num_vertices) {
                    continue;
                }
                const std::uint32_t offset_index =
                    ufbx_get_blend_shape_offset_index(shape, vertex);
                if (offset_index == UFBX_NO_INDEX) {
                    continue;
                }
                // Blender 会为每个偏移写权重，FBX 原生没有；缺省按 1
                const float offset_weight = shape->offset_weights.count > offset_index
                                                ? static_cast<float>(
                                                      shape->offset_weights.data[offset_index])
                                                : 1.0f;
                const ufbx_vec3 position =
                    ufbx_transform_direction(&world, shape->position_offsets.data[offset_index]);
                target.position_deltas_[i] = toGlm(position) * offset_weight;
                if (shape->normal_offsets.count > offset_index) {
                    const ufbx_vec3 normal = ufbx_transform_direction(
                        &world, shape->normal_offsets.data[offset_index]);
                    target.normal_deltas_[i] = toGlm(normal) * offset_weight;
                }
                has_offsets = true;
            }
            if (has_offsets) {
                targets.push_back(std::move(target));
            }
        }
    }
    return targets;
}

} // namespace ow::gfx::detail
