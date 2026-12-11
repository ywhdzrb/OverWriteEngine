// FBX 骨骼模型导入：ufbx 提取骨骼层次、逆绑定矩阵、蒙皮权重与烘焙动画。
// 职责：把 FBX（SkinnedMesh + SkinCluster + AnimStack）翻译成 SkeletalModel。
// 设计：
//   - 骨骼顺序按拓扑排序（父索引 < 子索引），与 glTF 导入一致
//   - 逆绑定矩阵用 ufbx_skin_cluster.geometry_to_bone（网格局部 → 骨骼空间）
//   - 动画用 ufbx_bake_anim 烘焙为线性关键帧；每个 anim_stack 一个剪辑
//   - 顶点按索引展开（不合并），蒙皮权重取前 4 个并归一化
//   - 材质只取基础色（贴图暂不支持）
// 坐标：ufbx 加载时统一转换到右手系 Y-up、米制。
// 依赖：ufbx（vendored）。

#include "ow/gfx/skinned_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include <ufbx.h>

#include "fbx_morph.hpp"

#include "ow/gfx/image_decode.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
namespace {

constexpr const char* kLogTag = "FBX 骨骼模型";

glm::mat4 toMat4(const ufbx_matrix& matrix) {
    glm::mat4 result(1.0f);
    for (int column = 0; column < 4; ++column) {
        result[column][0] = matrix.cols[column].x;
        result[column][1] = matrix.cols[column].y;
        result[column][2] = matrix.cols[column].z;
        result[column][3] = column == 3 ? 1.0f : 0.0f;
    }
    return result;
}

glm::vec3 toVec3(const ufbx_vec3& value) {
    return glm::vec3(value.x, value.y, value.z);
}

glm::quat toQuat(const ufbx_quat& value) {
    return glm::normalize(glm::quat(value.w, value.x, value.y, value.z));
}

glm::mat4 transformToMat4(const ufbx_transform& transform) {
    return glm::translate(glm::mat4(1.0f), toVec3(transform.translation)) *
           glm::mat4_cast(toQuat(transform.rotation)) *
           glm::scale(glm::mat4(1.0f), toVec3(transform.scale));
}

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

// 从 ufbx 纹理提取像素：优先内嵌 content，其次 texture_files 缓存，
// 最后按候选路径读外部文件（file.filename 是 ufbx 按 FBX 所在目录解析后的路径，
// 手工/第三方 FBX 可能只写相对名，需要与模型目录拼接后再尝试）。
// EXR 解码为 Rgba16Float，normal_map=true 时把 [-1,1] 法线映射到 [0,1]。
std::shared_ptr<ModelImage> extractTexture(const ufbx_scene* scene,
                                           const ufbx_texture* texture,
                                           std::string_view model_path,
                                           bool normal_map = false) {
    if (texture == nullptr) {
        return nullptr;
    }
    const unsigned char* data = nullptr;
    std::size_t size = 0;
    std::vector<unsigned char> file_data;

    if (texture->content.data != nullptr && texture->content.size > 0) {
        data = static_cast<const unsigned char*>(texture->content.data);
        size = texture->content.size;
    } else if (texture->file_index != UFBX_NO_INDEX &&
               texture->file_index < scene->texture_files.count) {
        const ufbx_texture_file& file = scene->texture_files.data[texture->file_index];
        if (file.content.data != nullptr && file.content.size > 0) {
            data = static_cast<const unsigned char*>(file.content.data);
            size = file.content.size;
        }
    }

    if (data == nullptr) {
        // 收集候选路径：ufbx 解析后的路径优先，其次原始字段，最后相对模型目录拼接
        std::vector<std::string> candidates;
        const auto push = [&candidates](const ufbx_string& value) {
            if (value.data != nullptr && value.length > 0) {
                candidates.emplace_back(value.data, value.length);
            }
        };
        if (texture->file_index != UFBX_NO_INDEX &&
            texture->file_index < scene->texture_files.count) {
            const ufbx_texture_file& file = scene->texture_files.data[texture->file_index];
            push(file.filename);
            push(file.absolute_filename);
            push(file.relative_filename);
        }
        push(texture->filename);
        push(texture->absolute_filename);
        push(texture->relative_filename);

        const std::filesystem::path model_dir =
            std::filesystem::path(std::string(model_path)).parent_path();
        const std::size_t original_count = candidates.size();
        for (std::size_t i = 0; i < original_count; ++i) {
            const std::filesystem::path candidate(candidates[i]);
            if (candidate.is_absolute()) {
                continue;
            }
            candidates.push_back((model_dir / candidate).string());
        }

        for (const std::string& file_path : candidates) {
            std::ifstream input(file_path, std::ios::binary | std::ios::ate);
            if (!input.is_open()) {
                continue;
            }
            const auto length = static_cast<std::size_t>(input.tellg());
            input.seekg(0);
            file_data.resize(length);
            input.read(reinterpret_cast<char*>(file_data.data()),
                       static_cast<std::streamsize>(length));
            if (input.good() || input.eof()) {
                data = file_data.data();
                size = file_data.size();
                break;
            }
        }
    }
    if (data == nullptr || size == 0) {
        OW_LOG_WARN("{}：贴图数据缺失（{}）", kLogTag, model_path);
        return nullptr;
    }

    const auto image = decodeImageMemory(
        std::span<const std::byte>(reinterpret_cast<const std::byte*>(data), size), normal_map);
    if (image == nullptr) {
        OW_LOG_WARN("{}：贴图解码失败（格式不支持或文件损坏）", kLogTag);
        return nullptr;
    }
    return image;
}

// 合成 ORM 贴图：R = AO（暂用 1.0）、G = roughness 灰度、B = metalness 灰度。
// 尺寸取 roughness（缺失则 metalness），最近邻缩放对齐。
std::shared_ptr<ModelImage> buildOrmImage(const std::shared_ptr<ModelImage>& roughness,
                                          const std::shared_ptr<ModelImage>& metalness) {
    const ModelImage* source = roughness != nullptr ? roughness.get() : metalness.get();
    if (source == nullptr || source->width_ == 0 || source->height_ == 0) {
        return nullptr;
    }
    auto image = std::make_shared<ModelImage>();
    image->width_ = source->width_;
    image->height_ = source->height_;
    image->pixels_.resize(static_cast<std::size_t>(image->width_) * image->height_ * 4U);

    const auto sample_gray = [&](const std::shared_ptr<ModelImage>& texture, std::uint32_t x,
                                 std::uint32_t y) -> std::uint8_t {
        if (texture == nullptr || texture->width_ == 0 || texture->height_ == 0) {
            return 255;
        }
        const std::uint32_t sx =
            static_cast<std::uint32_t>(static_cast<std::uint64_t>(x) * texture->width_ /
                                       image->width_);
        const std::uint32_t sy =
            static_cast<std::uint32_t>(static_cast<std::uint64_t>(y) * texture->height_ /
                                       image->height_);
        const std::array<std::uint8_t, 4> pixel = imagePixel8(*texture, sx, sy);
        const int r = static_cast<int>(pixel[0]);
        const int g = static_cast<int>(pixel[1]);
        const int b = static_cast<int>(pixel[2]);
        return static_cast<std::uint8_t>((r + g + b) / 3);
    };

    for (std::uint32_t y = 0; y < image->height_; ++y) {
        for (std::uint32_t x = 0; x < image->width_; ++x) {
            const std::size_t index =
                (static_cast<std::size_t>(y) * image->width_ + x) * 4U;
            image->pixels_[index] = static_cast<std::byte>(255);  // AO 占位
            image->pixels_[index + 1] = static_cast<std::byte>(sample_gray(roughness, x, y));
            image->pixels_[index + 2] = static_cast<std::byte>(sample_gray(metalness, x, y));
            image->pixels_[index + 3] = static_cast<std::byte>(255);
        }
    }
    return image;
}

// 判断贴图是否彩色（通道差异明显）：彩色 roughness 图通常是打包的 ORM 贴图
bool imageIsColorful(const ModelImage& image) noexcept {
    const std::size_t count = static_cast<std::size_t>(image.width_) * image.height_;
    if (count == 0) {
        return false;
    }
    const std::size_t step = std::max<std::size_t>(1, count / 512);
    for (std::size_t i = 0; i < count; i += step) {
        const auto pixel = imagePixel8(image, static_cast<std::uint32_t>(i % image.width_),
                                       static_cast<std::uint32_t>(i / image.width_));
        const int r = static_cast<int>(pixel[0]);
        const int g = static_cast<int>(pixel[1]);
        const int b = static_cast<int>(pixel[2]);
        if (std::abs(r - g) > 24 || std::abs(g - b) > 24 || std::abs(r - b) > 24) {
            return true;
        }
    }
    return false;
}

ModelMaterial readMaterial(const ufbx_scene* scene, const ufbx_material* material,
                           std::string_view path) {
    ModelMaterial result;
    if (material == nullptr) {
        return result;
    }
    result.name_ = material->name.data != nullptr
                       ? std::string(material->name.data, material->name.length)
                       : "";
    if (material->pbr.base_color.has_value) {
        const ufbx_vec4& color = material->pbr.base_color.value_vec4;
        result.base_color_ = {color.x, color.y, color.z, color.w};
    }
    if (material->pbr.roughness.has_value) {
        result.roughness_ = static_cast<float>(material->pbr.roughness.value_real);
    }
    if (material->pbr.metalness.has_value) {
        result.metallic_ = static_cast<float>(material->pbr.metalness.value_real);
    }
    if (material->pbr.base_color.texture != nullptr) {
        result.albedo_image_ = extractTexture(scene, material->pbr.base_color.texture, path);
        // 有贴图时基色乘以贴图（FBX 常见语义：base_color 为因子）
    }
    if (material->fbx.normal_map.texture != nullptr) {
        result.normal_image_ = extractTexture(scene, material->fbx.normal_map.texture, path, true);
    }
    // 自发光：颜色因子与贴图（Blender FBX 导出可能为空——字段默认 0/空）
    if (material->fbx.emission_color.has_value) {
        const ufbx_vec4& color = material->fbx.emission_color.value_vec4;
        result.emissive_color_ = {color.x, color.y, color.z};
    }
    if (material->fbx.emission_color.texture != nullptr) {
        result.emissive_image_ =
            extractTexture(scene, material->fbx.emission_color.texture, path);
    }
    // 环境光遮蔽：ufbx 的 pbr.ambient_occlusion（R 通道）
    if (material->pbr.ambient_occlusion.texture != nullptr) {
        result.occlusion_image_ =
            extractTexture(scene, material->pbr.ambient_occlusion.texture, path);
    }
    const ufbx_texture* roughness_texture = material->pbr.roughness.texture;
    const ufbx_texture* metalness_texture = material->pbr.metalness.texture;
    // 同一纹理/同一文件同时驱动 roughness 与 metalness：视为已打包的 ORM 图（R=AO/G/B）
    const bool packed_orm =
        roughness_texture != nullptr && metalness_texture != nullptr &&
        (roughness_texture == metalness_texture ||
         (roughness_texture->file_index != UFBX_NO_INDEX &&
          roughness_texture->file_index == metalness_texture->file_index));
    if (packed_orm) {
        result.metallic_roughness_image_ =
            extractTexture(scene, roughness_texture, path);
    } else {
        const std::shared_ptr<ModelImage> roughness_image =
            roughness_texture != nullptr ? extractTexture(scene, roughness_texture, path)
                                         : nullptr;
        const std::shared_ptr<ModelImage> metalness_image =
            metalness_texture != nullptr ? extractTexture(scene, metalness_texture, path)
                                         : nullptr;
        if (metalness_image == nullptr && roughness_image != nullptr &&
            imageIsColorful(*roughness_image)) {
            // 只有一张彩色 roughness 贴图：视为已打包的 ORM 图直接使用
            result.metallic_roughness_image_ = roughness_image;
        } else if (roughness_image != nullptr || metalness_image != nullptr) {
            result.metallic_roughness_image_ =
                buildOrmImage(roughness_image, metalness_image);
        }
    }
    return result;
}

} // namespace

ModelMaterial readFbxMaterial(const ufbx_scene* scene, const ufbx_material* material,
                              std::string_view model_path) {
    return readMaterial(scene, material, model_path);
}

SkeletalModel loadFbxSkeletalModel(std::string_view path) {
    const std::string file_path(path);
    ufbx_load_opts options{};
    // 保持源坐标系（通常 Z-up）：节点变换与蒙皮簇矩阵在同一空间，避免只转换其一导致错位；
    // 导入完成后由根骨骼统一施加 Z-up → Y-up 旋转。
    options.target_unit_meters = 1.0f;
    options.generate_missing_normals = true;

    ufbx_error error{};
    ufbx_scene* raw_scene = ufbx_load_file(file_path.c_str(), &options, &error);
    if (raw_scene == nullptr) {
        throw std::runtime_error(std::format(
            "FBX 骨骼模型加载失败：{}（{}）", path,
            error.description.data != nullptr
                ? std::string(error.description.data, error.description.length)
                : "未知错误"));
    }
    const std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(raw_scene,
                                                                       ufbx_free_scene);
    if (scene->skin_deformers.count == 0) {
        throw std::runtime_error("FBX 模型不含蒙皮：" + file_path);
    }

    // 蒙皮与关节：取第一个 skin deformer
    const ufbx_skin_deformer* skin = scene->skin_deformers.data[0];
    const std::size_t joint_count = skin->clusters.count;
    if (joint_count == 0) {
        throw std::runtime_error("FBX 蒙皮不含骨骼簇：" + file_path);
    }
    std::vector<const ufbx_node*> joint_nodes;
    joint_nodes.reserve(joint_count);
    std::unordered_map<const ufbx_node*, std::size_t> joint_lookup;
    joint_lookup.reserve(joint_count);
    for (std::size_t i = 0; i < joint_count; ++i) {
        const ufbx_node* bone = skin->clusters.data[i]->bone_node;
        if (bone == nullptr) {
            throw std::runtime_error("FBX 蒙皮簇缺少骨骼节点：" + file_path);
        }
        joint_nodes.push_back(bone);
        joint_lookup.emplace(bone, i);
    }

    // 拓扑排序：按 joint 祖先数量升序
    std::vector<std::size_t> depth(joint_count, 0);
    for (std::size_t i = 0; i < joint_count; ++i) {
        for (const ufbx_node* parent = joint_nodes[i]->parent; parent != nullptr;
             parent = parent->parent) {
            if (joint_lookup.contains(parent)) {
                ++depth[i];
            }
        }
    }
    std::vector<std::size_t> order(joint_count);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(),
                     [&depth](std::size_t a, std::size_t b) { return depth[a] < depth[b]; });
    std::vector<std::size_t> old_to_new(joint_count, 0);
    for (std::size_t i = 0; i < joint_count; ++i) {
        old_to_new[order[i]] = i;
    }

    std::vector<ow::anim::Bone> bones(joint_count);
    std::vector<glm::vec3> raw_translations(joint_count);
    std::vector<glm::quat> raw_rotations(joint_count);
    std::vector<glm::vec3> raw_scales(joint_count);
    // 根骨骼的非关节父链（armature 等）：并入 rest 与动画通道
    std::unordered_map<std::size_t, glm::mat4> root_parent_world;
    for (std::size_t new_index = 0; new_index < joint_count; ++new_index) {
        const std::size_t old_index = order[new_index];
        const ufbx_node* node = joint_nodes[old_index];
        const ufbx_skin_cluster* cluster = skin->clusters.data[old_index];
        ow::anim::Bone& bone = bones[new_index];
        bone.name_ = node->name.data != nullptr
                         ? std::string(node->name.data, node->name.length)
                         : "";
        if (node->parent != nullptr) {
            const auto parent_it = joint_lookup.find(node->parent);
            if (parent_it != joint_lookup.end()) {
                bone.parent_ = static_cast<int>(old_to_new[parent_it->second]);
            }
        }
        bone.inverse_bind_ = toMat4(cluster->geometry_to_bone);
        const ufbx_transform& local = node->local_transform;
        raw_translations[new_index] = toVec3(local.translation);
        raw_rotations[new_index] = toQuat(local.rotation);
        raw_scales[new_index] = toVec3(local.scale);
        bone.rest_translation_ = raw_translations[new_index];
        bone.rest_rotation_ = raw_rotations[new_index];
        bone.rest_scale_ = raw_scales[new_index];
        if (bone.parent_ < 0 && node->parent != nullptr) {
            // 根骨骼的父链不在骨架内：把祖先世界变换并入根骨骼局部变换
            const glm::mat4 parent_world = toMat4(node->parent->node_to_world);
            root_parent_world.emplace(new_index, parent_world);
            glm::vec3 translation(0.0f);
            glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
            glm::vec3 scale(1.0f);
            decomposeTrs(parent_world * transformToMat4(local), translation, rotation, scale);
            bone.rest_translation_ = translation;
            bone.rest_rotation_ = rotation;
            bone.rest_scale_ = scale;
        }
    }

    SkeletalModel model;
    model.skeleton_ = ow::anim::Skeleton(std::move(bones));
    if (!model.skeleton_.valid()) {
        throw std::runtime_error("FBX 骨骼拓扑非法：" + file_path);
    }

    // 网格：遍历带蒙皮的节点
    for (std::size_t node_index = 0; node_index < scene->nodes.count; ++node_index) {
        const ufbx_node* node = scene->nodes.data[node_index];
        const ufbx_mesh* mesh = node->mesh;
        if (mesh == nullptr || mesh->skin_deformers.count == 0) {
            continue;
        }
        const ufbx_skin_deformer* mesh_skin = mesh->skin_deformers.data[0];
        // mesh_skin 的 cluster 索引 → 全局骨骼索引
        std::vector<std::size_t> cluster_to_joint(mesh_skin->clusters.count, 0);
        for (std::size_t c = 0; c < mesh_skin->clusters.count; ++c) {
            const ufbx_node* bone = mesh_skin->clusters.data[c]->bone_node;
            const auto it = bone != nullptr ? joint_lookup.find(bone) : joint_lookup.end();
            if (it == joint_lookup.end()) {
                throw std::runtime_error("FBX 蒙皮簇骨骼不在 skin 关节列表中：" + file_path);
            }
            cluster_to_joint[c] = old_to_new[it->second];
        }

        SkinnedPart part;
        if (mesh->materials.count > 0) {
            part.material_ = readMaterial(scene.get(), mesh->materials.data[0], path);
        } else if (node->materials.count > 0) {
            part.material_ = readMaterial(scene.get(), node->materials.data[0], path);
        }

        part.vertices_.resize(mesh->num_indices);
        // 输出顶点（combined index）→ 逻辑顶点，形态键偏移按逻辑顶点查
        std::vector<std::uint32_t> logical_vertices(mesh->num_indices);
        for (std::size_t index = 0; index < mesh->num_indices; ++index) {
            SkinnedVertex& vertex = part.vertices_[index];
            const std::size_t vertex_index = mesh->vertex_indices.data[index];
            logical_vertices[index] = static_cast<std::uint32_t>(vertex_index);
            vertex.position_ = toVec3(mesh->vertices.data[vertex_index]);
            vertex.normal_ = mesh->vertex_normal.exists
                                 ? toVec3(ufbx_get_vertex_vec3(&mesh->vertex_normal, index))
                                 : glm::vec3(0.0f, 1.0f, 0.0f);
            vertex.uv_ = mesh->vertex_uv.exists
                             ? glm::vec2(ufbx_get_vertex_vec2(&mesh->vertex_uv, index).x,
                                         ufbx_get_vertex_vec2(&mesh->vertex_uv, index).y)
                             : glm::vec2(0.0f);
            if (mesh->vertex_color.exists) {
                const ufbx_vec4 color = ufbx_get_vertex_vec4(&mesh->vertex_color, index);
                vertex.color_ = glm::vec3(color.x, color.y, color.z);
            }

            const ufbx_skin_vertex& skin_vertex = mesh_skin->vertices.data[vertex_index];
            float weight_sum = 0.0f;
            std::uint32_t joint_indices[4]{0, 0, 0, 0};
            float joint_weights[4]{0.0f, 0.0f, 0.0f, 0.0f};
            const std::size_t used =
                std::min<std::size_t>(skin_vertex.num_weights, static_cast<std::size_t>(4));
            for (std::size_t k = 0; k < used; ++k) {
                const ufbx_skin_weight& weight =
                    mesh_skin->weights.data[skin_vertex.weight_begin + k];
                if (weight.cluster_index >= cluster_to_joint.size()) {
                    continue;
                }
                joint_indices[k] = static_cast<std::uint32_t>(cluster_to_joint[weight.cluster_index]);
                joint_weights[k] = static_cast<float>(weight.weight);
                weight_sum += joint_weights[k];
            }
            if (weight_sum > 1e-6f) {
                for (float& weight_value : joint_weights) {
                    weight_value /= weight_sum;
                }
            } else {
                joint_weights[0] = 1.0f;
            }
            vertex.joints_ = glm::uvec4(joint_indices[0], joint_indices[1], joint_indices[2],
                                        joint_indices[3]);
            vertex.weights_ = glm::vec4(joint_weights[0], joint_weights[1], joint_weights[2],
                                        joint_weights[3]);
        }

        // 面三角化（fan）
        part.indices_.reserve(mesh->num_triangles * 3);
        for (std::size_t face_index = 0; face_index < mesh->faces.count; ++face_index) {
            const ufbx_face& face = mesh->faces.data[face_index];
            if (face.num_indices < 3) {
                continue;
            }
            for (std::size_t k = 1; k + 1 < face.num_indices; ++k) {
                part.indices_.push_back(static_cast<std::uint32_t>(face.index_begin));
                part.indices_.push_back(
                    static_cast<std::uint32_t>(face.index_begin + k));
                part.indices_.push_back(
                    static_cast<std::uint32_t>(face.index_begin + k + 1));
            }
        }
        // 形态键增量是网格局部空间（与 vertices 一致），不做世界变换
        part.morphs_ = detail::readFbxMorphTargets(mesh, logical_vertices,
                                                   ufbx_identity_matrix);
        if (!part.vertices_.empty() && !part.indices_.empty()) {
            model.parts_.push_back(std::move(part));
        }
    }
    if (model.parts_.empty()) {
        throw std::runtime_error("FBX 骨骼模型不含可用网格：" + file_path);
    }

    // 动画：每个 anim_stack 一个剪辑，无法导出时回退到 scene->anim
    std::vector<std::pair<std::string, ufbx_anim*>> animations;
    if (scene->anim_stacks.count > 0) {
        for (std::size_t i = 0; i < scene->anim_stacks.count; ++i) {
            const ufbx_anim_stack* stack = scene->anim_stacks.data[i];
            if (stack->anim != nullptr) {
                animations.emplace_back(
                    stack->name.data != nullptr
                        ? std::string(stack->name.data, stack->name.length)
                        : std::format("clip_{}", i),
                    stack->anim);
            }
        }
    } else if (scene->anim != nullptr) {
        animations.emplace_back("default", scene->anim);
    }

    std::unordered_map<std::uint32_t, std::size_t> typed_to_joint;
    for (std::size_t i = 0; i < joint_count; ++i) {
        typed_to_joint.emplace(joint_nodes[i]->typed_id, i);
    }

    for (const auto& [clip_name, animation] : animations) {
        ufbx_error bake_error{};
        ufbx_baked_anim* baked = ufbx_bake_anim(scene.get(), animation, nullptr, &bake_error);
        if (baked == nullptr) {
            OW_LOG_WARN("{}：动画 {} 烘焙失败，已跳过", kLogTag, clip_name);
            continue;
        }
        const std::unique_ptr<ufbx_baked_anim, decltype(&ufbx_free_baked_anim)>
            bake_guard(baked, ufbx_free_baked_anim);

        std::vector<ow::anim::BoneChannels> channels(joint_count);
        for (std::size_t i = 0; i < joint_count; ++i) {
            // 初始通道使用原始局部 TRS（不含根父链）；稍后统一并入父链变换
            ow::anim::VectorChannel translation;
            translation.times_ = {0.0f};
            translation.values_ = {raw_translations[i]};
            channels[i].translation_ = std::move(translation);
            ow::anim::QuaternionChannel rotation;
            rotation.times_ = {0.0f};
            rotation.values_ = {raw_rotations[i]};
            channels[i].rotation_ = std::move(rotation);
            ow::anim::VectorChannel scale;
            scale.times_ = {0.0f};
            scale.values_ = {raw_scales[i]};
            channels[i].scale_ = std::move(scale);
        }

        float duration = 0.0f;
        for (std::size_t baked_index = 0; baked_index < baked->nodes.count; ++baked_index) {
            const ufbx_baked_node& baked_node = baked->nodes.data[baked_index];
            const auto joint_it = typed_to_joint.find(baked_node.typed_id);
            if (joint_it == typed_to_joint.end()) {
                continue;  // 非骨骼节点
            }
            const std::size_t bone_index = joint_it->second;

            if (baked_node.translation_keys.count > 0) {
                ow::anim::VectorChannel track;
                track.times_.reserve(baked_node.translation_keys.count);
                track.values_.reserve(baked_node.translation_keys.count);
                for (std::size_t k = 0; k < baked_node.translation_keys.count; ++k) {
                    const ufbx_baked_vec3& key = baked_node.translation_keys.data[k];
                    track.times_.push_back(static_cast<float>(key.time));
                    track.values_.push_back(toVec3(key.value));
                    duration = std::max(duration, static_cast<float>(key.time));
                }
                channels[bone_index].translation_ = std::move(track);
            }
            if (baked_node.rotation_keys.count > 0) {
                ow::anim::QuaternionChannel track;
                track.times_.reserve(baked_node.rotation_keys.count);
                track.values_.reserve(baked_node.rotation_keys.count);
                for (std::size_t k = 0; k < baked_node.rotation_keys.count; ++k) {
                    const ufbx_baked_quat& key = baked_node.rotation_keys.data[k];
                    track.times_.push_back(static_cast<float>(key.time));
                    track.values_.push_back(toQuat(key.value));
                    duration = std::max(duration, static_cast<float>(key.time));
                }
                channels[bone_index].rotation_ = std::move(track);
            }
            if (baked_node.scale_keys.count > 0) {
                ow::anim::VectorChannel track;
                track.times_.reserve(baked_node.scale_keys.count);
                track.values_.reserve(baked_node.scale_keys.count);
                for (std::size_t k = 0; k < baked_node.scale_keys.count; ++k) {
                    const ufbx_baked_vec3& key = baked_node.scale_keys.data[k];
                    track.times_.push_back(static_cast<float>(key.time));
                    track.values_.push_back(toVec3(key.value));
                    duration = std::max(duration, static_cast<float>(key.time));
                }
                channels[bone_index].scale_ = std::move(track);
            }
        }

        // 根骨骼的动画通道相对非关节父链：统一预乘父链世界变换
        for (const auto& [bone_index, parent_world] : root_parent_world) {
            ow::anim::BoneChannels& bone_channels = channels[bone_index];
            std::vector<float> times;
            const auto collect_times = [&times](const auto& track) {
                if (track) {
                    times.insert(times.end(), track->times_.begin(), track->times_.end());
                }
            };
            collect_times(bone_channels.translation_);
            collect_times(bone_channels.rotation_);
            collect_times(bone_channels.scale_);
            std::sort(times.begin(), times.end());
            times.erase(std::unique(times.begin(), times.end()), times.end());

            ow::anim::VectorChannel new_translation;
            ow::anim::QuaternionChannel new_rotation;
            ow::anim::VectorChannel new_scale;
            for (const float time : times) {
                const glm::vec3 translation =
                    bone_channels.translation_
                        ? ow::anim::sampleVector(*bone_channels.translation_, time)
                        : raw_translations[bone_index];
                const glm::quat rotation =
                    bone_channels.rotation_
                        ? ow::anim::sampleQuaternion(*bone_channels.rotation_, time)
                        : raw_rotations[bone_index];
                const glm::vec3 scale =
                    bone_channels.scale_
                        ? ow::anim::sampleVector(*bone_channels.scale_, time)
                        : raw_scales[bone_index];
                const glm::mat4 local = glm::translate(glm::mat4(1.0f), translation) *
                                        glm::mat4_cast(rotation) *
                                        glm::scale(glm::mat4(1.0f), scale);
                glm::vec3 full_translation(0.0f);
                glm::quat full_rotation(1.0f, 0.0f, 0.0f, 0.0f);
                glm::vec3 full_scale(1.0f);
                decomposeTrs(parent_world * local, full_translation, full_rotation, full_scale);
                new_translation.times_.push_back(time);
                new_translation.values_.push_back(full_translation);
                new_rotation.times_.push_back(time);
                new_rotation.values_.push_back(full_rotation);
                new_scale.times_.push_back(time);
                new_scale.values_.push_back(full_scale);
            }
            if (!times.empty()) {
                bone_channels.translation_ = std::move(new_translation);
                bone_channels.rotation_ = std::move(new_rotation);
                bone_channels.scale_ = std::move(new_scale);
            }
        }

        ow::anim::AnimationClip clip(clip_name, duration, std::move(channels), true);
        if (clip.valid()) {
            model.clips_.push_back(std::move(clip));
        } else {
            OW_LOG_WARN("{}：动画 {} 数据非法，已跳过", kLogTag, clip_name);
        }
    }

    OW_LOG_INFO("{}：{} 骨骼，{} 个网格块，{} 个动画剪辑（{}）", kLogTag,
                model.skeleton_.boneCount(), model.parts_.size(), model.clips_.size(), path);
    // 单 skin 兼容：主骨架/剪辑同时放入 skins_，Renderer 统一按 skins_ 取骨架
    model.skins_.push_back(SkeletalSkin{model.skeleton_, model.clips_});
    return model;
}

} // namespace ow::gfx
