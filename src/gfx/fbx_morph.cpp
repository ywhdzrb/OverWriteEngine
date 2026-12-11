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
    // 每个 blend channel 分配一个通道号：通道内多个 keyframe 形状按
    // target_weight 插值，由 Mesh/SkinnedMesh::setMorphChannelWeights 计算
    int next_channel = 0;
    for (std::size_t deformer_index = 0; deformer_index < mesh->blend_deformers.count;
         ++deformer_index) {
        const ufbx_blend_deformer* deformer = mesh->blend_deformers.data[deformer_index];
        for (std::size_t channel_index = 0; channel_index < deformer->channels.count;
             ++channel_index) {
            const ufbx_blend_channel* channel = deformer->channels.data[channel_index];
            if (channel->keyframes.count == 0) {
                continue;
            }
            const std::string channel_name =
                channel->name.data != nullptr
                    ? std::string(channel->name.data, channel->name.length)
                    : std::format("morph{}", next_channel);
            bool channel_has_shape = false;
            for (std::size_t keyframe_index = 0;
                 keyframe_index < channel->keyframes.count; ++keyframe_index) {
                const ufbx_blend_keyframe& keyframe =
                    channel->keyframes.data[keyframe_index];
                const ufbx_blend_shape* shape = keyframe.shape;
                if (shape == nullptr || shape->num_offsets == 0) {
                    continue;
                }
                MorphTarget target;
                // 单 keyframe 通道保留原名称；多 keyframe 加序号便于调试
                target.name_ = channel->keyframes.count > 1
                                   ? std::format("{}#{}", channel_name, keyframe_index)
                                   : channel_name;
                target.channel_name_ = channel_name;
                target.channel_ = next_channel;
                target.target_weight_ = static_cast<float>(keyframe.target_weight);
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
                    const float offset_weight =
                        shape->offset_weights.count > offset_index
                            ? static_cast<float>(shape->offset_weights.data[offset_index])
                            : 1.0f;
                    const ufbx_vec3 position = ufbx_transform_direction(
                        &world, shape->position_offsets.data[offset_index]);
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
                    channel_has_shape = true;
                }
            }
            if (channel_has_shape) {
                ++next_channel;
            }
        }
    }
    return targets;
}

} // namespace ow::gfx::detail
