// glTF 形态键权重动画解析实现。

#include "ow/gfx/morph_animation.hpp"

#include <cgltf.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace ow::gfx {

std::vector<MorphClipBinding> loadGltfMorphClips(std::string_view path) {
    const std::string file_path(path);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    if (cgltf_parse_file(&options, file_path.c_str(), &raw) != cgltf_result_success ||
        raw == nullptr) {
        throw std::runtime_error("glTF 解析失败（形态键动画）：" + file_path);
    }
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, data.get(), file_path.c_str()) !=
        cgltf_result_success) {
        throw std::runtime_error("glTF buffer 加载失败（形态键动画）：" + file_path);
    }

    std::vector<MorphClipBinding> bindings;
    for (cgltf_size animation_index = 0; animation_index < data->animations_count;
         ++animation_index) {
        const cgltf_animation& animation = data->animations[animation_index];
        for (cgltf_size channel_index = 0; channel_index < animation.channels_count;
             ++channel_index) {
            const cgltf_animation_channel& channel = animation.channels[channel_index];
            if (channel.target_path != cgltf_animation_path_type_weights ||
                channel.target_node == nullptr || channel.target_node->mesh == nullptr ||
                channel.sampler == nullptr) {
                continue;
            }
            const cgltf_mesh* mesh = channel.target_node->mesh;
            if (mesh->primitives_count == 0 ||
                mesh->primitives[0].targets_count == 0) {
                continue;
            }
            const std::uint32_t target_count =
                static_cast<std::uint32_t>(mesh->primitives[0].targets_count);
            const cgltf_animation_sampler& sampler = *channel.sampler;
            if (sampler.input == nullptr || sampler.output == nullptr ||
                sampler.input->count == 0) {
                continue;
            }
            const cgltf_size keys = sampler.input->count;
            const bool cubic =
                sampler.interpolation == cgltf_interpolation_type_cubic_spline;
            const cgltf_size expected =
                keys * static_cast<cgltf_size>(target_count) * (cubic ? 3U : 1U);
            if (sampler.output->count < expected) {
                continue;
            }
            std::vector<float> times(keys);
            for (cgltf_size k = 0; k < keys; ++k) {
                cgltf_accessor_read_float(sampler.input, k, &times[k], 1);
            }
            std::vector<std::vector<float>> weights(keys);
            for (cgltf_size k = 0; k < keys; ++k) {
                weights[k].resize(target_count);
                const cgltf_size base =
                    cubic ? (k * 3U + 1U) * target_count : k * target_count;
                for (std::uint32_t t = 0; t < target_count; ++t) {
                    float value = 0.0f;
                    cgltf_accessor_read_float(sampler.output, base + t, &value, 1);
                    weights[k][t] = value;
                }
            }
            const anim::MorphInterpolation interpolation =
                sampler.interpolation == cgltf_interpolation_type_step
                    ? anim::MorphInterpolation::Step
                    : anim::MorphInterpolation::Linear;
            const std::string name =
                animation.name != nullptr ? animation.name : "weights";
            const std::string node_name =
                channel.target_node->name != nullptr ? channel.target_node->name
                                                     : "node";
            MorphClipBinding binding;
            binding.name_ = name;
            binding.node_name_ = node_name;
            binding.node_index_ = static_cast<std::uint32_t>(
                channel.target_node - data->nodes);
            binding.target_count_ = target_count;
            // 先取 duration：实参求值顺序未定，std::move(times) 可能先清空 times
            const float duration = times.empty() ? 0.0f : times.back();
            binding.clip_ = anim::MorphClip(name, duration, true, target_count,
                                             std::move(times), std::move(weights),
                                             interpolation);
            bindings.push_back(std::move(binding));
        }
    }
    return bindings;
}

} // namespace ow::gfx
