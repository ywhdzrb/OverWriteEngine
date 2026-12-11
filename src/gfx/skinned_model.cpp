// 骨骼模型导入实现：glTF 每个 skin → Skeleton（拓扑排序 + 关节重映射），
// 网格按 node.skin 分组写入 SkinnedPart::skin_index_，animation → 每 skin 的 AnimationClip。
// 依赖：cgltf（实现单元在 mesh_loader.cpp）、GLM、日志。

#include "ow/gfx/skinned_model.hpp"

#include "data_uri.hpp"

#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <cgltf.h>

#include "ow/gfx/image_decode.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
namespace {

constexpr const char* kLogTag = "骨骼模型";

glm::mat4 nodeLocalTransform(const cgltf_node* node) {
    glm::mat4 local(1.0f);
    cgltf_node_transform_local(node, glm::value_ptr(local));
    return local;
}

// 局部矩阵分解（仅 T*R*S）：平移取第 4 列，缩放取各轴长度，旋转由归一化基构造。
// 骨骼负缩放极罕见，不处理行列式翻转。
void decomposeTrs(const glm::mat4& matrix, glm::vec3& translation, glm::quat& rotation,
                  glm::vec3& scale) {
    translation = glm::vec3(matrix[3]);
    const glm::vec3 axis_x(matrix[0]);
    const glm::vec3 axis_y(matrix[1]);
    const glm::vec3 axis_z(matrix[2]);
    scale = glm::vec3(glm::length(axis_x), glm::length(axis_y), glm::length(axis_z));
    glm::mat3 basis(1.0f);
    if (scale.x > 1e-8f) {
        basis[0] = axis_x / scale.x;
    }
    if (scale.y > 1e-8f) {
        basis[1] = axis_y / scale.y;
    }
    if (scale.z > 1e-8f) {
        basis[2] = axis_z / scale.z;
    }
    rotation = glm::normalize(glm::quat_cast(basis));
}

glm::mat4 nodeWorldTransform(const cgltf_node* node) {
    glm::mat4 world = nodeLocalTransform(node);
    for (const cgltf_node* parent = node->parent; parent != nullptr; parent = parent->parent) {
        world = nodeLocalTransform(parent) * world;
    }
    return world;
}

glm::vec2 readVec2(const cgltf_accessor* accessor, std::size_t index) {
    float values[2]{};
    if (!cgltf_accessor_read_float(accessor, index, values, 2)) {
        return glm::vec2(0.0f);
    }
    return glm::vec2(values[0], values[1]);
}

glm::vec3 readVec3(const cgltf_accessor* accessor, std::size_t index) {
    float values[3]{};
    if (!cgltf_accessor_read_float(accessor, index, values, 3)) {
        return glm::vec3(0.0f);
    }
    return glm::vec3(values[0], values[1], values[2]);
}

glm::vec3 readVec3Or(const cgltf_accessor* accessor, std::size_t index, const glm::vec3& fallback) {
    return accessor != nullptr ? readVec3(accessor, index) : fallback;
}

glm::quat readQuat(const cgltf_accessor* accessor, std::size_t index) {
    float values[4]{0.0f, 0.0f, 0.0f, 1.0f};
    if (!cgltf_accessor_read_float(accessor, index, values, 4)) {
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    return glm::normalize(glm::quat(values[3], values[0], values[1], values[2]));
}

const cgltf_accessor* findAttribute(const cgltf_primitive& primitive, cgltf_attribute_type type) {
    for (cgltf_size i = 0; i < primitive.attributes_count; ++i) {
        if (primitive.attributes[i].type == type) {
            return primitive.attributes[i].data;
        }
    }
    return nullptr;
}

std::vector<std::byte> readFileBytes(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error(std::format("无法读取文件：{}", path));
    }
    const std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) {
        throw std::runtime_error(std::format("读取文件失败：{}", path));
    }
    return bytes;
}

ModelMaterial readMaterial(
    const cgltf_material* material, std::string_view path,
    const std::function<std::shared_ptr<ModelImage>(const cgltf_image*, bool)>& load_image) {
    ModelMaterial result;
    if (material == nullptr) {
        return result;
    }
    result.name_ = material->name != nullptr ? material->name : "";
    const cgltf_pbr_metallic_roughness& pbr = material->pbr_metallic_roughness;
    result.base_color_ = {pbr.base_color_factor[0], pbr.base_color_factor[1],
                          pbr.base_color_factor[2], pbr.base_color_factor[3]};
    result.metallic_ = pbr.metallic_factor;
    result.roughness_ = pbr.roughness_factor;
    result.double_sided_ = material->double_sided != 0;
    result.alpha_blend_ = material->alpha_mode == cgltf_alpha_mode_blend;
    if (material->alpha_mode == cgltf_alpha_mode_mask) {
        result.alpha_cutoff_ = material->alpha_cutoff;
    }
    if (pbr.base_color_texture.texture != nullptr) {
        result.albedo_image_ = load_image(pbr.base_color_texture.texture->image, false);
    }
    if (material->normal_texture.texture != nullptr) {
        result.normal_image_ = load_image(material->normal_texture.texture->image, true);
    }
    if (pbr.metallic_roughness_texture.texture != nullptr) {
        result.metallic_roughness_image_ =
            load_image(pbr.metallic_roughness_texture.texture->image, false);
    }
    if (material->occlusion_texture.texture != nullptr) {
        result.occlusion_image_ =
            load_image(material->occlusion_texture.texture->image, false);
    }
    result.emissive_color_ = {material->emissive_factor[0], material->emissive_factor[1],
                              material->emissive_factor[2]};
    if (material->has_emissive_strength != 0) {
        result.emissive_color_ *= material->emissive_strength.emissive_strength;
    }
    if (material->emissive_texture.texture != nullptr) {
        result.emissive_image_ = load_image(material->emissive_texture.texture->image, false);
    }
    (void)path;
    return result;
}

// 读取一个动画采样器的关键帧时间轴
std::vector<float> readKeyTimes(const cgltf_accessor* input) {
    std::vector<float> times(input->count);
    for (cgltf_size i = 0; i < input->count; ++i) {
        float time = 0.0f;
        if (!cgltf_accessor_read_float(input, i, &time, 1)) {
            throw std::runtime_error("动画关键帧时间读取失败");
        }
        times[i] = time;
    }
    return times;
}

} // namespace

SkeletalModel loadGltfSkeletalModel(std::string_view path) {
    const std::string file_path(path);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    const cgltf_result parse_result = cgltf_parse_file(&options, file_path.c_str(), &raw);
    if (parse_result != cgltf_result_success) {
        throw std::runtime_error(std::format("骨骼模型解析失败：错误码 {}（{}）",
                                             static_cast<int>(parse_result), file_path));
    }
    const std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, data.get(), file_path.c_str()) != cgltf_result_success) {
        throw std::runtime_error("骨骼模型缓冲区加载失败：" + file_path);
    }
    if (data->skins_count == 0) {
        throw std::runtime_error("模型不含 skin：" + file_path);
    }

    // 贴图：GLB 内嵌 buffer_view 或外部 URI；同一图像按颜色/法线用途分别缓存
    const std::string base_dir =
        std::filesystem::path(file_path).parent_path().string();
    std::unordered_map<const cgltf_image*,
                       std::pair<std::shared_ptr<ModelImage>, std::shared_ptr<ModelImage>>>
        image_cache;
    const std::function<std::shared_ptr<ModelImage>(const cgltf_image*, bool)> load_image =
        [&](const cgltf_image* image, bool normal_map) -> std::shared_ptr<ModelImage> {
        if (image == nullptr) {
            return nullptr;
        }
        auto& cache_slot = image_cache[image];
        std::shared_ptr<ModelImage>& cached = normal_map ? cache_slot.second : cache_slot.first;
        if (cached != nullptr) {
            return cached;
        }
        const unsigned char* encoded = nullptr;
        int encoded_size = 0;
        std::vector<std::byte> file_bytes;
        if (image->buffer_view != nullptr) {
            const cgltf_buffer_view* view = image->buffer_view;
            const std::byte* base = static_cast<const std::byte*>(view->data);
            if (base == nullptr && view->buffer != nullptr) {
                base = static_cast<const std::byte*>(view->buffer->data);
                if (base != nullptr) {
                    base += view->offset;
                }
            }
            if (base != nullptr) {
                encoded = reinterpret_cast<const unsigned char*>(base);
                encoded_size = static_cast<int>(view->size);
            }
        } else if (image->uri != nullptr) {
            const std::string_view uri(image->uri);
            if (uri.starts_with("data:")) {
                if (!detail::decodeDataUri(uri, file_bytes)) {
                    OW_LOG_WARN("{}：data URI 贴图解码失败（{}）", kLogTag, file_path);
                    return nullptr;
                }
            } else {
                const std::filesystem::path image_path =
                    std::filesystem::path(base_dir) / std::filesystem::path(uri);
                try {
                    file_bytes = readFileBytes(image_path.string());
                } catch (const std::exception& error) {
                    // 贴图缺失/不可读不阻断模型加载：对应材质贴图为空
                    OW_LOG_WARN("{}：贴图读取失败（{}）：{}", kLogTag, image_path.string(),
                                error.what());
                    return nullptr;
                }
            }
            encoded = reinterpret_cast<const unsigned char*>(file_bytes.data());
            encoded_size = static_cast<int>(file_bytes.size());
        }
        if (encoded == nullptr || encoded_size <= 0) {
            return nullptr;
        }
        const auto decoded = decodeImageMemory(
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(encoded),
                                       static_cast<std::size_t>(encoded_size)),
            normal_map);
        if (decoded == nullptr) {
            OW_LOG_WARN("{}：骨骼模型贴图解码失败（{}）", kLogTag, file_path);
            return nullptr;
        }
        cached = decoded;
        return decoded;
    };

    // 每个 skin 独立建骨架：拓扑排序、逆绑定矩阵与 rest TRS
    struct SkinContext {
        std::size_t joint_count = 0;
        std::unordered_map<const cgltf_node*, std::size_t> joint_lookup;
        std::vector<std::size_t> old_to_new;
    };
    SkeletalModel model;
    std::vector<SkinContext> skin_contexts;
    skin_contexts.reserve(data->skins_count);
    model.skins_.reserve(data->skins_count);
    for (cgltf_size skin_index = 0; skin_index < data->skins_count; ++skin_index) {
        const cgltf_skin& skin = data->skins[skin_index];
        SkinContext context;
        context.joint_count = skin.joints_count;
        if (context.joint_count == 0) {
            throw std::runtime_error("skin 不含关节：" + file_path);
        }
        context.joint_lookup.reserve(context.joint_count);
        for (std::size_t i = 0; i < context.joint_count; ++i) {
            context.joint_lookup.emplace(skin.joints[i], i);
        }

        // 拓扑排序：按 joint 祖先数升序，保证父索引 < 子索引
        std::vector<std::size_t> depth(context.joint_count, 0);
        for (std::size_t i = 0; i < context.joint_count; ++i) {
            for (const cgltf_node* parent = skin.joints[i]->parent; parent != nullptr;
                 parent = parent->parent) {
                if (context.joint_lookup.contains(parent)) {
                    ++depth[i];
                }
            }
        }
        std::vector<std::size_t> order(context.joint_count);
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(),
                         [&depth](std::size_t a, std::size_t b) { return depth[a] < depth[b]; });
        context.old_to_new.assign(context.joint_count, 0);
        for (std::size_t i = 0; i < context.joint_count; ++i) {
            context.old_to_new[order[i]] = i;
        }

        // 构建骨架：名字、父索引、逆绑定矩阵、rest TRS
        std::vector<ow::anim::Bone> bones(context.joint_count);
        for (std::size_t new_index = 0; new_index < context.joint_count; ++new_index) {
            const std::size_t old_index = order[new_index];
            const cgltf_node* node = skin.joints[old_index];
            ow::anim::Bone& bone = bones[new_index];
            bone.name_ = node->name != nullptr ? node->name : "";
            if (node->parent != nullptr) {
                const auto parent_it = context.joint_lookup.find(node->parent);
                if (parent_it != context.joint_lookup.end()) {
                    bone.parent_ = static_cast<int>(context.old_to_new[parent_it->second]);
                } else {
                    OW_LOG_WARN("{}：关节 {} 的父节点不是关节，丢失父级变换", kLogTag, bone.name_);
                }
            }
            if (skin.inverse_bind_matrices != nullptr) {
                float values[16]{};
                if (!cgltf_accessor_read_float(skin.inverse_bind_matrices, old_index, values, 16)) {
                    throw std::runtime_error("逆绑定矩阵读取失败：" + file_path);
                }
                bone.inverse_bind_ = glm::make_mat4(values);
            }
            const glm::mat4 local = nodeLocalTransform(node);
            glm::vec3 scale(1.0f);
            glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
            glm::vec3 translation(0.0f);
            decomposeTrs(local, translation, rotation, scale);
            bone.rest_translation_ = translation;
            bone.rest_rotation_ = rotation;
            bone.rest_scale_ = scale;
        }

        SkeletalSkin skin_data;
        skin_data.skeleton_ = ow::anim::Skeleton(std::move(bones));
        if (!skin_data.skeleton_.valid()) {
            throw std::runtime_error("骨骼拓扑非法：" + file_path);
        }
        model.skins_.push_back(std::move(skin_data));
        skin_contexts.push_back(std::move(context));
    }

    // 网格：只处理绑定到该 skin 的节点
    for (cgltf_size node_index = 0; node_index < data->nodes_count; ++node_index) {
        const cgltf_node* node = &data->nodes[node_index];
        if (node->mesh == nullptr) {
            continue;
        }
        if (node->skin == nullptr) {
            continue;
        }
        const std::size_t skin_index =
            static_cast<std::size_t>(node->skin - data->skins);
        if (skin_index >= skin_contexts.size()) {
            OW_LOG_WARN("{}：网格节点引用未知 skin，跳过", kLogTag);
            continue;
        }
        const SkinContext& skin_context = skin_contexts[skin_index];
        const glm::mat4 mesh_world = nodeWorldTransform(node);
        const glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(mesh_world)));

        for (cgltf_size primitive_index = 0; primitive_index < node->mesh->primitives_count;
             ++primitive_index) {
            const cgltf_primitive& primitive = node->mesh->primitives[primitive_index];
            if (primitive.type != cgltf_primitive_type_triangles) {
                OW_LOG_WARN("{}：跳过非三角形图元", kLogTag);
                continue;
            }
            const cgltf_accessor* positions = findAttribute(primitive, cgltf_attribute_type_position);
            if (positions == nullptr) {
                continue;
            }
            const cgltf_accessor* normals = findAttribute(primitive, cgltf_attribute_type_normal);
            const cgltf_accessor* uvs = findAttribute(primitive, cgltf_attribute_type_texcoord);
            const cgltf_accessor* colors = findAttribute(primitive, cgltf_attribute_type_color);
            const cgltf_accessor* joints = findAttribute(primitive, cgltf_attribute_type_joints);
            const cgltf_accessor* weights = findAttribute(primitive, cgltf_attribute_type_weights);

            SkinnedPart part;
            part.skin_index_ = static_cast<std::uint32_t>(skin_index);
            part.material_ = readMaterial(primitive.material, path, load_image);
            part.vertices_.resize(positions->count);
            for (cgltf_size i = 0; i < positions->count; ++i) {
                SkinnedVertex& vertex = part.vertices_[i];
                // 顶点入 skin 空间：位置按网格节点世界变换，法线按逆转置
                vertex.position_ = glm::vec3(mesh_world * glm::vec4(readVec3(positions, i), 1.0f));
                const glm::vec3 normal = readVec3Or(normals, i, glm::vec3(0.0f, 1.0f, 0.0f));
                vertex.normal_ = glm::length(normal) > 1e-8f
                                     ? glm::normalize(normal_matrix * normal)
                                     : glm::vec3(0.0f, 1.0f, 0.0f);
                vertex.uv_ = uvs != nullptr ? readVec2(uvs, i) : glm::vec2(0.0f);
                if (colors != nullptr) {
                    float values[4]{1.0f, 1.0f, 1.0f, 1.0f};
                    if (cgltf_accessor_read_float(colors, i, values, 4)) {
                        vertex.color_ = glm::vec3(values[0], values[1], values[2]);
                    }
                }
                if (joints != nullptr && weights != nullptr) {
                    cgltf_uint joint_values[4]{0, 0, 0, 0};
                    float weight_values[4]{0.0f, 0.0f, 0.0f, 0.0f};
                    cgltf_accessor_read_uint(joints, i, joint_values, 4);
                    cgltf_accessor_read_float(weights, i, weight_values, 4);
                    float weight_sum = 0.0f;
                    for (int k = 0; k < 4; ++k) {
                        const std::size_t old_joint =
                            joint_values[k] < skin_context.joint_count ? joint_values[k] : 0;
                        vertex.joints_[k] = static_cast<std::uint32_t>(
                            skin_context.old_to_new[old_joint]);
                        vertex.weights_[k] = std::max(weight_values[k], 0.0f);
                        weight_sum += vertex.weights_[k];
                    }
                    if (weight_sum > 1e-6f) {
                        vertex.weights_ /= weight_sum;
                    } else {
                        vertex.weights_ = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                    }
                } else {
                    vertex.joints_ = glm::uvec4(0);
                    vertex.weights_ = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                }
            }

            // 形态键：网格空间增量，跟随 mesh_world（GPU 蒙皮会再应用关节矩阵）
            for (cgltf_size target_index = 0; target_index < primitive.targets_count;
                 ++target_index) {
                const cgltf_morph_target& target = primitive.targets[target_index];
                const cgltf_accessor* morph_positions = nullptr;
                const cgltf_accessor* morph_normals = nullptr;
                for (cgltf_size a = 0; a < target.attributes_count; ++a) {
                    const cgltf_attribute& attribute = target.attributes[a];
                    if (attribute.type == cgltf_attribute_type_position &&
                        attribute.index == 0) {
                        morph_positions = attribute.data;
                    } else if (attribute.type == cgltf_attribute_type_normal &&
                               attribute.index == 0) {
                        morph_normals = attribute.data;
                    }
                }
                if (morph_positions == nullptr ||
                    morph_positions->count != positions->count) {
                    continue;
                }
                MorphTarget morph;
                morph.name_ = std::format("target{}", target_index);
                morph.position_deltas_.resize(positions->count, glm::vec3(0.0f));
                morph.normal_deltas_.resize(positions->count, glm::vec3(0.0f));
                for (cgltf_size i = 0; i < positions->count; ++i) {
                    float delta[3]{};
                    cgltf_accessor_read_float(morph_positions, i, delta, 3);
                    morph.position_deltas_[i] =
                        glm::mat3(mesh_world) * glm::vec3(delta[0], delta[1], delta[2]);
                    if (morph_normals != nullptr &&
                        morph_normals->count == positions->count) {
                        float normal_delta[3]{};
                        cgltf_accessor_read_float(morph_normals, i, normal_delta, 3);
                        morph.normal_deltas_[i] =
                            normal_matrix *
                            glm::vec3(normal_delta[0], normal_delta[1], normal_delta[2]);
                    }
                }
                part.morphs_.push_back(std::move(morph));
            }

            if (primitive.indices != nullptr) {
                part.indices_.resize(primitive.indices->count);
                for (cgltf_size i = 0; i < primitive.indices->count; ++i) {
                    cgltf_uint index = 0;
                    if (!cgltf_accessor_read_uint(primitive.indices, i, &index, 1)) {
                        throw std::runtime_error("索引读取失败：" + file_path);
                    }
                    if (index >= part.vertices_.size()) {
                        throw std::runtime_error("索引越界：" + file_path);
                    }
                    part.indices_[i] = index;
                }
            } else {
                part.indices_.resize(part.vertices_.size());
                std::iota(part.indices_.begin(), part.indices_.end(), 0U);
            }
            if (!part.vertices_.empty() && !part.indices_.empty()) {
                model.parts_.push_back(std::move(part));
            }
        }
    }
    if (model.parts_.empty()) {
        throw std::runtime_error("骨骼模型不含可用网格：" + file_path);
    }

    // 动画：每个 skin 独立构建剪辑（只驱动本 skin 的关节）
    for (std::size_t skin_index = 0; skin_index < model.skins_.size(); ++skin_index) {
        const SkinContext& context = skin_contexts[skin_index];
        const ow::anim::Skeleton& skeleton = model.skins_[skin_index].skeleton_;
        // 动画：每个剪辑覆盖全部骨骼通道，缺失通道用 rest TRS 单帧填充
        for (cgltf_size animation_index = 0; animation_index < data->animations_count;
             ++animation_index) {
            const cgltf_animation& animation = data->animations[animation_index];
            std::vector<ow::anim::BoneChannels> channels(context.joint_count);
            for (std::size_t i = 0; i < context.joint_count; ++i) {
                const ow::anim::Bone& bone = skeleton.bone(i);
                ow::anim::VectorChannel translation;
                translation.times_ = {0.0f};
                translation.values_ = {bone.rest_translation_};
                channels[i].translation_ = std::move(translation);
                ow::anim::QuaternionChannel rotation;
                rotation.times_ = {0.0f};
                rotation.values_ = {bone.rest_rotation_};
                channels[i].rotation_ = std::move(rotation);
                ow::anim::VectorChannel scale;
                scale.times_ = {0.0f};
                scale.values_ = {bone.rest_scale_};
                channels[i].scale_ = std::move(scale);
            }

            float duration = 0.0f;
            bool warned_cubic = false;
            bool warned_step = false;
            for (cgltf_size channel_index = 0; channel_index < animation.channels_count;
                 ++channel_index) {
                const cgltf_animation_channel& channel = animation.channels[channel_index];
                const cgltf_animation_sampler* sampler = channel.sampler;
                if (channel.target_node == nullptr || sampler == nullptr) {
                    continue;
                }
                const auto joint_it = context.joint_lookup.find(channel.target_node);
                if (joint_it == context.joint_lookup.end()) {
                    OW_LOG_WARN("{}：动画通道目标不是骨骼节点，忽略", kLogTag);
                    continue;
                }
                const std::size_t bone_index = context.old_to_new[joint_it->second];

                const bool cubic =
                    sampler->interpolation == cgltf_interpolation_type_cubic_spline;
                if (cubic && !warned_cubic) {
                    OW_LOG_WARN("{}：CUBICSPLINE 插值按关键值导入（切线忽略）", kLogTag);
                    warned_cubic = true;
                }
                if (sampler->interpolation == cgltf_interpolation_type_step && !warned_step) {
                    OW_LOG_WARN("{}：STEP 插值按线性导入", kLogTag);
                    warned_step = true;
                }
                const std::size_t stride = cubic ? 3 : 1;
                const std::size_t key_count = sampler->input->count;
                if (key_count == 0) {
                    continue;
                }
                std::vector<float> times = readKeyTimes(sampler->input);
                duration = std::max(duration, times.back());

                if (channel.target_path == cgltf_animation_path_type_translation) {
                    ow::anim::VectorChannel track;
                    track.times_ = std::move(times);
                    track.values_.resize(key_count);
                    for (std::size_t i = 0; i < key_count; ++i) {
                        track.values_[i] = readVec3(sampler->output, i * stride + (cubic ? 1 : 0));
                    }
                    channels[bone_index].translation_ = std::move(track);
                } else if (channel.target_path == cgltf_animation_path_type_rotation) {
                    ow::anim::QuaternionChannel track;
                    track.times_ = std::move(times);
                    track.values_.resize(key_count);
                    for (std::size_t i = 0; i < key_count; ++i) {
                        track.values_[i] = readQuat(sampler->output, i * stride + (cubic ? 1 : 0));
                    }
                    channels[bone_index].rotation_ = std::move(track);
                } else if (channel.target_path == cgltf_animation_path_type_scale) {
                    ow::anim::VectorChannel track;
                    track.times_ = std::move(times);
                    track.values_.resize(key_count);
                    for (std::size_t i = 0; i < key_count; ++i) {
                        track.values_[i] = readVec3(sampler->output, i * stride + (cubic ? 1 : 0));
                    }
                    channels[bone_index].scale_ = std::move(track);
                } else {
                    OW_LOG_WARN("{}：暂不支持 morph 权重动画", kLogTag);
                }
            }

            const std::string clip_name =
                animation.name != nullptr ? animation.name : std::format("clip_{}", animation_index);
            ow::anim::AnimationClip clip(clip_name, duration, std::move(channels), true);
            if (!clip.valid()) {
                OW_LOG_WARN("{}：动画 {} 数据非法，已跳过", kLogTag, clip_name);
                continue;
            }
            model.skins_[skin_index].clips_.push_back(std::move(clip));
        }

    }

    // 主 skin 兼容字段（单 skin 调用方继续使用 skeleton_/clips_）
    model.skeleton_ = model.skins_.front().skeleton_;
    model.clips_ = model.skins_.front().clips_;

    OW_LOG_INFO("{}：{} 个 skin，主骨架 {} 骨骼，{} 个网格块，{} 个动画剪辑（{}）", kLogTag,
                model.skins_.size(), model.skeleton_.boneCount(), model.parts_.size(),
                model.clips_.size(), path);
    return model;
}

SkeletalModel loadSkeletalModel(std::string_view path) {
    std::string extension = std::filesystem::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (extension == ".fbx") {
        return loadFbxSkeletalModel(path);
    }
    return loadGltfSkeletalModel(path);
}

} // namespace ow::gfx