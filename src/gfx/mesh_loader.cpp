// 模型加载实现：OBJ（tinyobjloader）/ glTF·GLB（cgltf）/ FBX（ufbx）。
// 解析层只产出 MeshData；GPU 上传由 Mesh 负责。

#include "ow/gfx/mesh_loader.hpp"

#include "fbx_morph.hpp"

#include "data_uri.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "ow/gfx/image_decode.hpp"
#include "ow/log.hpp"

// OBJ
#define TINYOBJLOADER_IMPLEMENTATION
#include <tiny_obj_loader.h>

// glTF / GLB
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

// FBX
#include <ufbx.h>

namespace ow::gfx {
namespace {

// 面法线累加（面积加权）：仅在模型缺少法线时使用
void generateMissingNormals(MeshData& mesh) {
    bool missing = false;
    for (const Vertex& vertex : mesh.vertices_) {
        if (glm::dot(vertex.normal_, vertex.normal_) < 1e-8f) {
            missing = true;
            break;
        }
    }
    if (!missing) {
        return;
    }
    for (Vertex& vertex : mesh.vertices_) {
        vertex.normal_ = glm::vec3(0.0f);
    }
    for (std::size_t i = 0; i + 2 < mesh.indices_.size(); i += 3) {
        Vertex& a = mesh.vertices_[mesh.indices_[i]];
        Vertex& b = mesh.vertices_[mesh.indices_[i + 1]];
        Vertex& c = mesh.vertices_[mesh.indices_[i + 2]];
        const glm::vec3 normal =
            glm::cross(b.position_ - a.position_, c.position_ - a.position_);
        a.normal_ += normal;
        b.normal_ += normal;
        c.normal_ += normal;
    }
    for (Vertex& vertex : mesh.vertices_) {
        const float length = glm::length(vertex.normal_);
        vertex.normal_ = length > 1e-6f ? vertex.normal_ / length : glm::vec3{0.0f, 1.0f, 0.0f};
    }
}

void validate(MeshData& mesh, std::string_view path) {
    if (mesh.vertices_.empty() || mesh.indices_.empty()) {
        throw std::runtime_error(std::format("模型不含几何数据：{}", path));
    }
    if (mesh.indices_.size() % 3 != 0) {
        throw std::runtime_error(std::format("模型索引不是三角形列表：{}", path));
    }
    for (const std::uint32_t index : mesh.indices_) {
        if (index >= mesh.vertices_.size()) {
            throw std::runtime_error(std::format("模型索引越界：{}", path));
        }
    }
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

std::string lowerExtension(std::string_view path) {
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos) {
        return {};
    }
    std::string extension(path.substr(dot + 1));
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

} // namespace

MeshData loadObjData(std::string_view path) {
    tinyobj::ObjReaderConfig config;
    config.triangulate = true;
    tinyobj::ObjReader reader;
    if (!reader.ParseFromFile(std::string(path), config)) {
        throw std::runtime_error(std::format("OBJ 解析失败：{}（{}）", path, reader.Error()));
    }
    if (!reader.Error().empty()) {
        throw std::runtime_error(std::format("OBJ 文件有错误：{}：{}", path, reader.Error()));
    }

    const tinyobj::attrib_t& attrib = reader.GetAttrib();
    const std::vector<tinyobj::shape_t>& shapes = reader.GetShapes();

    MeshData mesh;
    // (位置, 法线, UV) 组合去重：OBJ 的面索引是按属性分离的
    std::map<std::tuple<int, int, int>, std::uint32_t> unique_vertices;
    for (const tinyobj::shape_t& shape : shapes) {
        for (const tinyobj::index_t& index : shape.mesh.indices) {
            const std::tuple<int, int, int> key{index.vertex_index, index.normal_index,
                                                index.texcoord_index};
            const auto existing = unique_vertices.find(key);
            if (existing != unique_vertices.end()) {
                mesh.indices_.push_back(existing->second);
                continue;
            }

            Vertex vertex;
            const std::size_t vi = static_cast<std::size_t>(index.vertex_index) * 3U;
            vertex.position_ = {attrib.vertices[vi], attrib.vertices[vi + 1],
                                attrib.vertices[vi + 2]};
            if (index.normal_index >= 0) {
                const std::size_t ni = static_cast<std::size_t>(index.normal_index) * 3U;
                vertex.normal_ = {attrib.normals[ni], attrib.normals[ni + 1],
                                  attrib.normals[ni + 2]};
            }
            if (index.texcoord_index >= 0) {
                const std::size_t ti = static_cast<std::size_t>(index.texcoord_index) * 2U;
                // OBJ 的 UV 原点在左下，引擎约定 v=0 对应图片顶部
                vertex.uv_ = {attrib.texcoords[ti], 1.0f - attrib.texcoords[ti + 1]};
            }
            const auto id = static_cast<std::uint32_t>(mesh.vertices_.size());
            unique_vertices.emplace(key, id);
            mesh.vertices_.push_back(vertex);
            mesh.indices_.push_back(id);
        }
    }

    generateMissingNormals(mesh);
    validate(mesh, path);
    OW_LOG_INFO("OBJ 已加载：{}（{} 顶点，{} 三角形，{} 形状）", path, mesh.vertices_.size(),
                mesh.indices_.size() / 3, shapes.size());
    return mesh;
}

namespace {

// glTF/GLB：按 primitive 拆分（独立材质），完成节点变换与线性混合蒙皮
std::vector<SubMeshData> loadGltfParts(std::string_view path) {
    const std::string file_path(path);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    cgltf_result result = cgltf_parse_file(&options, file_path.c_str(), &raw);
    if (result != cgltf_result_success || raw == nullptr) {
        throw std::runtime_error(
            std::format("glTF/GLB 解析失败：{}（错误码 {}）", path, static_cast<int>(result)));
    }
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    result = cgltf_load_buffers(&options, data.get(), file_path.c_str());
    if (result != cgltf_result_success) {
        throw std::runtime_error(
            std::format("glTF buffer 加载失败：{}（错误码 {}；.gltf 的外部 .bin 需相对文件目录可访问）",
                        path, static_cast<int>(result)));
    }

    // 节点世界变换缓存（蒙皮与多级节点都会复用）
    std::unordered_map<const cgltf_node*, glm::mat4> world_cache;
    const std::function<glm::mat4(const cgltf_node*)> node_world = [&](const cgltf_node* node) {
        const auto cached = world_cache.find(node);
        if (cached != world_cache.end()) {
            return cached->second;
        }
        glm::mat4 local(1.0f);
        if (node->has_matrix) {
            local = glm::make_mat4(node->matrix);
        } else {
            const glm::vec3 translation{node->translation[0], node->translation[1],
                                        node->translation[2]};
            const glm::quat rotation{node->rotation[3], node->rotation[0], node->rotation[1],
                                     node->rotation[2]};
            const glm::vec3 scale{node->scale[0], node->scale[1], node->scale[2]};
            local = glm::translate(glm::mat4(1.0f), translation) * glm::mat4_cast(rotation) *
                    glm::scale(glm::mat4(1.0f), scale);
        }
        const glm::mat4 world = node->parent != nullptr ? node_world(node->parent) * local : local;
        world_cache.emplace(node, world);
        return world;
    };

    const std::string base_dir = std::filesystem::path(file_path).parent_path().string();
    std::unordered_map<const cgltf_image*,
                       std::pair<std::shared_ptr<ModelImage>, std::shared_ptr<ModelImage>>>
        image_cache;

    // 贴图：GLB 内嵌 buffer_view 或外部 URI；EXR 解码为线性 Rgba16Float，其余 RGBA8
    // 同一图像可能分别按颜色/法线用途加载，缓存按用途分开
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
                    OW_LOG_WARN("data URI 贴图解码失败：{}", path);
                    return nullptr;
                }
            } else {
                const std::filesystem::path image_path =
                    std::filesystem::path(base_dir) / std::filesystem::path(uri);
                file_bytes = readFileBytes(image_path.string());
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
            OW_LOG_WARN("贴图解码失败：{}", path);
            return nullptr;
        }
        cached = decoded;
        return decoded;
    };

    const auto read_material = [&](const cgltf_material* material) {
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
        // 切线空间法线贴图（线性；缺失时渲染器用平面法线回退）
        if (material->normal_texture.texture != nullptr) {
            result.normal_image_ = load_image(material->normal_texture.texture->image, true);
        }
        // glTF metallic-roughness：G=roughness、B=metallic（线性）；R 通道留给 AO
        if (pbr.metallic_roughness_texture.texture != nullptr) {
            result.metallic_roughness_image_ =
                load_image(pbr.metallic_roughness_texture.texture->image, false);
        }
        // 环境光遮蔽贴图（R 通道；glTF occlusionTexture）
        if (material->occlusion_texture.texture != nullptr) {
            result.occlusion_image_ =
                load_image(material->occlusion_texture.texture->image, false);
        }
        // 自发光颜色因子；KHR_materials_emissive_strength 直接折叠进因子，
        // 引擎没有单独的自发光强度参数（贴图与因子在 glTF 中是相乘关系）。
        result.emissive_color_ = {material->emissive_factor[0], material->emissive_factor[1],
                                  material->emissive_factor[2]};
        if (material->has_emissive_strength != 0) {
            result.emissive_color_ *= material->emissive_strength.emissive_strength;
        }
        if (material->emissive_texture.texture != nullptr) {
            result.emissive_image_ = load_image(material->emissive_texture.texture->image, false);
        }
        return result;
    };

    // 蒙皮矩阵：inverse(meshWorld) * jointWorld * inverseBind
    const auto compute_joint_matrices = [&](const cgltf_skin* skin,
                                            const glm::mat4& mesh_world) {
        std::vector<glm::mat4> matrices;
        if (skin == nullptr || skin->joints_count == 0) {
            return matrices;
        }
        std::vector<glm::mat4> inverse_bind(skin->joints_count, glm::mat4(1.0f));
        if (skin->inverse_bind_matrices != nullptr) {
            for (cgltf_size j = 0; j < skin->joints_count; ++j) {
                float values[16]{};
                cgltf_accessor_read_float(skin->inverse_bind_matrices, j, values, 16);
                inverse_bind[j] = glm::make_mat4(values);
            }
        }
        const glm::mat4 inverse_mesh = glm::inverse(mesh_world);
        matrices.reserve(skin->joints_count);
        for (cgltf_size j = 0; j < skin->joints_count; ++j) {
            matrices.push_back(inverse_mesh * node_world(skin->joints[j]) * inverse_bind[j]);
        }
        return matrices;
    };

    std::vector<SubMeshData> parts;
    const auto append_primitive = [&](const cgltf_primitive& primitive,
                                      const glm::mat4& mesh_world,
                                      const std::vector<glm::mat4>& joint_matrices) {
        if (primitive.type != cgltf_primitive_type_triangles) {
            return;
        }
        const cgltf_accessor* positions = nullptr;
        const cgltf_accessor* normals = nullptr;
        const cgltf_accessor* uvs = nullptr;
        const cgltf_accessor* colors = nullptr;
        const cgltf_accessor* joint_indices = nullptr;
        const cgltf_accessor* joint_weights = nullptr;
        for (cgltf_size i = 0; i < primitive.attributes_count; ++i) {
            const cgltf_attribute& attribute = primitive.attributes[i];
            switch (attribute.type) {
                case cgltf_attribute_type_position:
                    positions = attribute.data;
                    break;
                case cgltf_attribute_type_normal:
                    normals = attribute.data;
                    break;
                case cgltf_attribute_type_texcoord:
                    if (attribute.index == 0) {
                        uvs = attribute.data;
                    }
                    break;
                case cgltf_attribute_type_color:
                    if (attribute.index == 0) {
                        colors = attribute.data;
                    }
                    break;
                case cgltf_attribute_type_joints:
                    if (attribute.index == 0) {
                        joint_indices = attribute.data;
                    }
                    break;
                case cgltf_attribute_type_weights:
                    if (attribute.index == 0) {
                        joint_weights = attribute.data;
                    }
                    break;
                default:
                    break;
            }
        }
        if (positions == nullptr) {
            return;
        }

        SubMeshData part;
        part.material_ = read_material(primitive.material);
        // MMD 物理刚体辅助网格（mmd_tools_rigid）不是角色外观，跳过
        if (part.material_.name_.starts_with("mmd_tools_rigid")) {
            return;
        }
        const bool skinned = !joint_matrices.empty() && joint_indices != nullptr &&
                             joint_weights != nullptr;
        const glm::mat3 mesh_normal_matrix =
            glm::transpose(glm::inverse(glm::mat3(mesh_world)));

        const cgltf_size count = positions->count;
        part.geometry_.vertices_.reserve(count);
        std::vector<glm::mat4> final_matrices;
        final_matrices.reserve(count);
        for (cgltf_size i = 0; i < count; ++i) {
            float position[3]{};
            float normal[3]{};
            float uv[2]{};
            float color[4]{1.0f, 1.0f, 1.0f, 1.0f};
            cgltf_accessor_read_float(positions, i, position, 3);
            if (normals != nullptr) {
                cgltf_accessor_read_float(normals, i, normal, 3);
            }
            if (uvs != nullptr) {
                cgltf_accessor_read_float(uvs, i, uv, 2);
            }
            if (colors != nullptr) {
                if (colors->type == cgltf_type_vec4) {
                    cgltf_accessor_read_float(colors, i, color, 4);
                } else if (colors->type == cgltf_type_vec3) {
                    cgltf_accessor_read_float(colors, i, color, 3);
                }
            }

            glm::mat4 final_matrix = mesh_world;
            glm::mat3 final_normal_matrix = mesh_normal_matrix;
            if (skinned) {
                float joints[4]{};
                float weights[4]{};
                cgltf_accessor_read_float(joint_indices, i, joints, 4);
                cgltf_accessor_read_float(joint_weights, i, weights, 4);
                glm::mat4 skin_matrix(0.0f);
                float weight_sum = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    const int joint = std::clamp(static_cast<int>(joints[k]), 0,
                                                 static_cast<int>(joint_matrices.size()) - 1);
                    const float weight = std::max(weights[k], 0.0f);
                    skin_matrix += joint_matrices[static_cast<std::size_t>(joint)] * weight;
                    weight_sum += weight;
                }
                if (weight_sum > 1e-4f) {
                    skin_matrix *= 1.0f / weight_sum;
                    final_matrix = mesh_world * skin_matrix;
                    final_normal_matrix = glm::mat3(final_matrix);
                }
            }

            Vertex vertex;
            vertex.position_ = glm::vec3(
                final_matrix * glm::vec4(position[0], position[1], position[2], 1.0f));
            if (normals != nullptr) {
                vertex.normal_ = glm::normalize(
                    final_normal_matrix * glm::vec3(normal[0], normal[1], normal[2]));
            }
            vertex.uv_ = {uv[0], uv[1]};  // glTF UV 原点在左上，与引擎约定一致
            vertex.color_ = glm::vec3(color[0], color[1], color[2]);
            part.geometry_.vertices_.push_back(vertex);
            final_matrices.push_back(final_matrix);
        }

        // 形态键：逐顶点位置/法线增量，按与顶点相同的世界/蒙皮矩阵变换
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
                morph_positions->count != count) {
                continue;
            }
            MorphTarget morph;
            morph.name_ = std::format("target{}", target_index);
            morph.position_deltas_.resize(count, glm::vec3(0.0f));
            morph.normal_deltas_.resize(count, glm::vec3(0.0f));
            for (cgltf_size i = 0; i < count; ++i) {
                float delta[3]{};
                cgltf_accessor_read_float(morph_positions, i, delta, 3);
                morph.position_deltas_[i] = glm::vec3(
                    final_matrices[i] * glm::vec4(delta[0], delta[1], delta[2], 0.0f));
                if (morph_normals != nullptr && morph_normals->count == count) {
                    float normal_delta[3]{};
                    cgltf_accessor_read_float(morph_normals, i, normal_delta, 3);
                    morph.normal_deltas_[i] = glm::mat3(final_matrices[i]) *
                                              glm::vec3(normal_delta[0], normal_delta[1],
                                                        normal_delta[2]);
                }
            }
            part.geometry_.morphs_.push_back(std::move(morph));
        }

        if (primitive.indices != nullptr) {
            const cgltf_size index_count = primitive.indices->count;
            part.geometry_.indices_.reserve(index_count);
            for (cgltf_size i = 0; i < index_count; ++i) {
                part.geometry_.indices_.push_back(
                    static_cast<std::uint32_t>(cgltf_accessor_read_index(primitive.indices, i)));
            }
        } else {
            for (cgltf_size i = 0; i < count; ++i) {
                part.geometry_.indices_.push_back(static_cast<std::uint32_t>(i));
            }
        }

        generateMissingNormals(part.geometry_);
        validate(part.geometry_, path);
        parts.push_back(std::move(part));
    };

    std::vector<bool> used_meshes(data->meshes_count, false);
    for (cgltf_size node_index = 0; node_index < data->nodes_count; ++node_index) {
        const cgltf_node& node = data->nodes[node_index];
        if (node.mesh == nullptr) {
            continue;
        }
        const glm::mat4 mesh_world = node_world(&node);
        const std::vector<glm::mat4> joint_matrices =
            compute_joint_matrices(node.skin, mesh_world);
        const std::size_t mesh_index = static_cast<std::size_t>(node.mesh - data->meshes);
        used_meshes[mesh_index] = true;
        for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p) {
            append_primitive(node.mesh->primitives[p], mesh_world, joint_matrices);
        }
    }
    for (cgltf_size mesh_index = 0; mesh_index < data->meshes_count; ++mesh_index) {
        if (used_meshes[mesh_index]) {
            continue;
        }
        const cgltf_mesh& gltf_mesh = data->meshes[mesh_index];
        for (cgltf_size p = 0; p < gltf_mesh.primitives_count; ++p) {
            append_primitive(gltf_mesh.primitives[p], glm::mat4(1.0f), {});
        }
    }

    OW_LOG_INFO("glTF 已加载：{}（{} 个 primitive，{} 个节点，{} 张贴图）", path, parts.size(),
                data->nodes_count, image_cache.size());
    return parts;
}

} // namespace

MeshData loadGltfData(std::string_view path) {
    const std::vector<SubMeshData> parts = loadGltfParts(path);
    MeshData merged;
    std::size_t morph_count = 0;
    for (const SubMeshData& part : parts) {
        morph_count = std::max(morph_count, part.geometry_.morphs_.size());
    }
    merged.morphs_.resize(morph_count);
    for (std::size_t target = 0; target < morph_count; ++target) {
        merged.morphs_[target].name_ = std::format("target{}", target);
    }
    for (const SubMeshData& part : parts) {
        const auto base = static_cast<std::uint32_t>(merged.vertices_.size());
        merged.vertices_.insert(merged.vertices_.end(), part.geometry_.vertices_.begin(),
                                part.geometry_.vertices_.end());
        merged.indices_.reserve(merged.indices_.size() + part.geometry_.indices_.size());
        for (const std::uint32_t index : part.geometry_.indices_) {
            merged.indices_.push_back(base + index);
        }
        for (std::size_t target = 0; target < morph_count; ++target) {
            MorphTarget& merged_target = merged.morphs_[target];
            const std::size_t part_vertex_count = part.geometry_.vertices_.size();
            if (target < part.geometry_.morphs_.size() &&
                part.geometry_.morphs_[target].position_deltas_.size() ==
                    part_vertex_count) {
                const MorphTarget& part_target = part.geometry_.morphs_[target];
                merged_target.position_deltas_.insert(
                    merged_target.position_deltas_.end(),
                    part_target.position_deltas_.begin(),
                    part_target.position_deltas_.end());
                if (part_target.normal_deltas_.size() == part_vertex_count) {
                    merged_target.normal_deltas_.insert(
                        merged_target.normal_deltas_.end(),
                        part_target.normal_deltas_.begin(),
                        part_target.normal_deltas_.end());
                } else {
                    merged_target.normal_deltas_.insert(
                        merged_target.normal_deltas_.end(), part_vertex_count,
                        glm::vec3(0.0f));
                }
            } else {
                merged_target.position_deltas_.insert(
                    merged_target.position_deltas_.end(), part_vertex_count,
                    glm::vec3(0.0f));
                merged_target.normal_deltas_.insert(
                    merged_target.normal_deltas_.end(), part_vertex_count,
                    glm::vec3(0.0f));
            }
        }
    }
    validate(merged, path);
    OW_LOG_INFO("glTF 合并完成：{}（{} 顶点，{} 三角形）", path, merged.vertices_.size(),
                merged.indices_.size() / 3);
    return merged;
}

MeshData loadFbxData(std::string_view path) {
    const std::string file_path(path);
    ufbx_load_opts options{};
    options.target_axes = ufbx_axes_right_handed_y_up;  // 引擎使用右手系 Y-up
    options.target_unit_meters = 1.0f;                  // 归一化到米
    options.generate_missing_normals = true;

    ufbx_error error{};
    ufbx_scene* raw = ufbx_load_file(file_path.c_str(), &options, &error);
    if (raw == nullptr) {
        throw std::runtime_error(std::format(
            "FBX 加载失败：{}（{}）", path,
            std::string(error.description.data != nullptr ? error.description.data : "",
                        error.description.data != nullptr ? error.description.length : 0)));
    }
    std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(raw, ufbx_free_scene);

    MeshData mesh;
    std::vector<std::uint32_t> triangle_indices;
    // 每个 node 的形态键增量，最后按名字合并到整体网格
    struct NodeMorphs {
        std::size_t vertex_offset_ = 0;
        std::size_t vertex_count_ = 0;
        std::vector<MorphTarget> targets_;
    };
    std::vector<NodeMorphs> node_morphs;
    for (std::size_t node_index = 0; node_index < scene->nodes.count; ++node_index) {
        const ufbx_node* node = scene->nodes.data[node_index];
        const ufbx_mesh* fbx_mesh = node->mesh;
        if (fbx_mesh == nullptr) {
            continue;
        }
        const ufbx_matrix& world = node->geometry_to_world;
        // FBX 的 combined vertex index 在一份 mesh 内唯一，可去重
        std::unordered_map<std::uint32_t, std::uint32_t> unique_vertices;
        // 输出顶点 → ufbx 逻辑顶点（形态键偏移按逻辑顶点索引）
        std::vector<std::uint32_t> node_logical;
        for (std::size_t face_index = 0; face_index < fbx_mesh->faces.count; ++face_index) {
            const ufbx_face face = fbx_mesh->faces.data[face_index];
            if (face.num_indices < 3) {
                continue;
            }
            // 输出缓冲需要容纳三角化后的索引数：3 * (n - 2)；返回值是三角形数量
            triangle_indices.resize((face.num_indices - 2) * 3);
            const std::uint32_t triangle_count = ufbx_triangulate_face(
                triangle_indices.data(), triangle_indices.size(), fbx_mesh, face);
            for (std::uint32_t triangle = 0; triangle < triangle_count; ++triangle) {
                for (std::uint32_t corner = 0; corner < 3; ++corner) {
                    const std::uint32_t source = triangle_indices[triangle * 3 + corner];
                    const auto existing = unique_vertices.find(source);
                    if (existing != unique_vertices.end()) {
                        mesh.indices_.push_back(existing->second);
                        continue;
                    }

                    Vertex vertex;
                    const ufbx_vec3 position =
                        ufbx_get_vertex_vec3(&fbx_mesh->vertex_position, source);
                    const ufbx_vec3 world_position = ufbx_transform_position(&world, position);
                    vertex.position_ = {static_cast<float>(world_position.x),
                                        static_cast<float>(world_position.y),
                                        static_cast<float>(world_position.z)};

                    if (fbx_mesh->vertex_normal.exists &&
                        source < fbx_mesh->vertex_normal.indices.count) {
                        const ufbx_vec3 normal =
                            ufbx_get_vertex_vec3(&fbx_mesh->vertex_normal, source);
                        const ufbx_vec3 world_normal = ufbx_transform_direction(&world, normal);
                        const glm::vec3 converted{static_cast<float>(world_normal.x),
                                                  static_cast<float>(world_normal.y),
                                                  static_cast<float>(world_normal.z)};
                        const float length = glm::length(converted);
                        vertex.normal_ =
                            length > 1e-6f ? converted / length : glm::vec3{0.0f, 1.0f, 0.0f};
                    }
                    if (fbx_mesh->vertex_uv.exists &&
                        source < fbx_mesh->vertex_uv.indices.count) {
                        const ufbx_vec2 uv = fbx_mesh->vertex_uv.values.data[
                            static_cast<std::size_t>(fbx_mesh->vertex_uv.indices.data[source])];
                        // FBX/Blender 的 UV 原点在左下，引擎约定 v=0 对应图片顶部
                        vertex.uv_ = {static_cast<float>(uv.x), 1.0f - static_cast<float>(uv.y)};
                    }

                    const auto id = static_cast<std::uint32_t>(mesh.vertices_.size());
                    unique_vertices.emplace(source, id);
                    node_logical.push_back(
                        static_cast<std::uint32_t>(fbx_mesh->vertex_indices.data[source]));
                    mesh.vertices_.push_back(vertex);
                    mesh.indices_.push_back(id);
                }
            }
        }
        NodeMorphs node_morph;
        node_morph.vertex_offset_ = mesh.vertices_.size() - node_logical.size();
        node_morph.vertex_count_ = node_logical.size();
        node_morph.targets_ =
            detail::readFbxMorphTargets(fbx_mesh, node_logical, world);
        if (!node_morph.targets_.empty()) {
            node_morphs.push_back(std::move(node_morph));
        }
    }

    // 合并各 node 的形态键：按「通道名 + target_weight」归组，增量拼接到整体
    // 顶点区间，缺失部分补零；多 node 的同名通道（身体/衣服等）共享一个权重
    if (!node_morphs.empty()) {
        struct MergedKey {
            std::string channel_name_;
            float target_weight_ = 1.0f;
        };
        std::vector<MergedKey> merged_keys;
        for (const NodeMorphs& node_morph : node_morphs) {
            for (const MorphTarget& target : node_morph.targets_) {
                const std::string& channel_name = target.channel_name_.empty()
                                                      ? target.name_
                                                      : target.channel_name_;
                const auto existing = std::find_if(
                    merged_keys.begin(), merged_keys.end(),
                    [&](const MergedKey& key) {
                        return key.channel_name_ == channel_name &&
                               std::abs(key.target_weight_ - target.target_weight_) <
                                   1e-6f;
                    });
                std::size_t target_index = 0;
                if (existing == merged_keys.end()) {
                    target_index = mesh.morphs_.size();
                    MorphTarget merged;
                    merged.name_ = target.name_;
                    merged.channel_name_ = target.channel_name_;
                    merged.target_weight_ = target.target_weight_;
                    merged.position_deltas_.assign(mesh.vertices_.size(), glm::vec3(0.0f));
                    merged.normal_deltas_.assign(mesh.vertices_.size(), glm::vec3(0.0f));
                    mesh.morphs_.push_back(std::move(merged));
                    merged_keys.push_back({channel_name, target.target_weight_});
                } else {
                    target_index = static_cast<std::size_t>(
                        std::distance(merged_keys.begin(), existing));
                }
                MorphTarget& merged = mesh.morphs_[target_index];
                std::copy(target.position_deltas_.begin(), target.position_deltas_.end(),
                          merged.position_deltas_.begin() +
                              static_cast<std::ptrdiff_t>(node_morph.vertex_offset_));
                if (target.normal_deltas_.size() == target.position_deltas_.size()) {
                    std::copy(target.normal_deltas_.begin(),
                              target.normal_deltas_.end(),
                              merged.normal_deltas_.begin() +
                                  static_cast<std::ptrdiff_t>(
                                      node_morph.vertex_offset_));
                }
            }
        }
        // 按通道名分配全局通道号（不同 node 的同名通道合并）
        std::unordered_map<std::string, int> channel_ids;
        for (MorphTarget& target : mesh.morphs_) {
            const std::string& channel_name = target.channel_name_.empty()
                                                  ? target.name_
                                                  : target.channel_name_;
            const auto [it, inserted] =
                channel_ids.emplace(channel_name, static_cast<int>(channel_ids.size()));
            (void)inserted;
            target.channel_ = it->second;
        }
    }

    generateMissingNormals(mesh);
    validate(mesh, path);
    OW_LOG_INFO("FBX 已加载：{}（{} 顶点，{} 三角形，{} node{}）", path, mesh.vertices_.size(),
                mesh.indices_.size() / 3, scene->nodes.count,
                mesh.morphs_.empty() ? "" : std::format("，{} 个形态键", mesh.morphs_.size()));
    return mesh;
}

MeshData loadMeshData(std::string_view path) {
    const std::string extension = lowerExtension(path);
    if (extension == "obj") {
        return loadObjData(path);
    }
    if (extension == "gltf" || extension == "glb") {
        return loadGltfData(path);
    }
    if (extension == "fbx") {
        return loadFbxData(path);
    }
    throw std::runtime_error(
        std::format("不支持的模型格式：{}（支持 .obj/.gltf/.glb/.fbx）", path));
}

std::vector<SubMeshData> loadModelParts(std::string_view path) {
    const std::string extension = lowerExtension(path);
    if (extension == "gltf" || extension == "glb") {
        return loadGltfParts(path);
    }
    if (extension == "obj") {
        SubMeshData part;
        part.geometry_ = loadObjData(path);
        return {std::move(part)};
    }
    if (extension == "fbx") {
        SubMeshData part;
        part.geometry_ = loadFbxData(path);
        // 材质：二次加载 scene 提取第一个材质（occlusion/emissive 等贴图）。
        // 静态 FBX 预览/测试路径，双重解析的开销可接受。
        ufbx_load_opts options{};
        options.target_axes = ufbx_axes_right_handed_y_up;
        options.target_unit_meters = 1.0f;
        ufbx_error error{};
        const std::string file_path(path);
        ufbx_scene* raw = ufbx_load_file(file_path.c_str(), &options, &error);
        if (raw != nullptr) {
            std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(raw,
                                                                         ufbx_free_scene);
            if (scene->materials.count > 0) {
                part.material_ =
                    readFbxMaterial(scene.get(), scene->materials.data[0], path);
            }
        }
        return {std::move(part)};
    }
    throw std::runtime_error(
        std::format("不支持的模型格式：{}（支持 .obj/.gltf/.glb/.fbx）", path));
}

} // namespace ow::gfx
