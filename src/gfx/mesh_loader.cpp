// 模型加载实现：OBJ（tinyobjloader）/ glTF·GLB（cgltf）/ FBX（ufbx）。
// 解析层只产出 MeshData；GPU 上传由 Mesh 负责。

#include "ow/gfx/mesh_loader.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <glm/gtc/type_ptr.hpp>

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

MeshData loadGltfData(std::string_view path) {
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

    MeshData mesh;
    std::vector<bool> used_meshes(data->meshes_count, false);

    const auto appendPrimitive = [&](const cgltf_primitive& primitive, const glm::mat4& world) {
        if (primitive.type != cgltf_primitive_type_triangles) {
            return;
        }
        const cgltf_accessor* positions = nullptr;
        const cgltf_accessor* normals = nullptr;
        const cgltf_accessor* uvs = nullptr;
        const cgltf_accessor* colors = nullptr;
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
                default:
                    break;
            }
        }
        if (positions == nullptr) {
            return;
        }

        glm::vec3 material_color{1.0f};
        if (primitive.material != nullptr) {
            const cgltf_float* factor =
                primitive.material->pbr_metallic_roughness.base_color_factor;
            material_color = {factor[0], factor[1], factor[2]};
        }

        const glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(world)));
        const std::size_t base = mesh.vertices_.size();
        const cgltf_size count = positions->count;
        mesh.vertices_.reserve(base + count);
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

            Vertex vertex;
            vertex.position_ = glm::vec3(world * glm::vec4(position[0], position[1], position[2], 1.0f));
            vertex.normal_ = normals != nullptr
                                 ? glm::normalize(normal_matrix *
                                                  glm::vec3(normal[0], normal[1], normal[2]))
                                 : glm::vec3(0.0f);
            vertex.uv_ = {uv[0], uv[1]};  // glTF UV 原点在左上，与引擎约定一致
            vertex.color_ = glm::vec3(color[0], color[1], color[2]) * material_color;
            mesh.vertices_.push_back(vertex);
        }

        if (primitive.indices != nullptr) {
            const cgltf_size index_count = primitive.indices->count;
            mesh.indices_.reserve(mesh.indices_.size() + index_count);
            for (cgltf_size i = 0; i < index_count; ++i) {
                mesh.indices_.push_back(static_cast<std::uint32_t>(
                    base + cgltf_accessor_read_index(primitive.indices, i)));
            }
        } else {
            for (cgltf_size i = 0; i < count; ++i) {
                mesh.indices_.push_back(static_cast<std::uint32_t>(base + i));
            }
        }
    };

    // 通过节点加载（节点带世界变换；glTF 多实例/层级都能覆盖）
    for (cgltf_size node_index = 0; node_index < data->nodes_count; ++node_index) {
        const cgltf_node& node = data->nodes[node_index];
        if (node.mesh == nullptr) {
            continue;
        }
        float matrix[16]{};
        cgltf_node_transform_world(&node, matrix);
        const glm::mat4 world = glm::make_mat4(matrix);
        const std::size_t mesh_index = static_cast<std::size_t>(node.mesh - data->meshes);
        used_meshes[mesh_index] = true;
        for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p) {
            appendPrimitive(node.mesh->primitives[p], world);
        }
    }
    // 未被节点引用的 mesh：按单位变换加载
    for (cgltf_size mesh_index = 0; mesh_index < data->meshes_count; ++mesh_index) {
        if (used_meshes[mesh_index]) {
            continue;
        }
        const cgltf_mesh& gltf_mesh = data->meshes[mesh_index];
        for (cgltf_size p = 0; p < gltf_mesh.primitives_count; ++p) {
            appendPrimitive(gltf_mesh.primitives[p], glm::mat4(1.0f));
        }
    }

    generateMissingNormals(mesh);
    validate(mesh, path);
    OW_LOG_INFO("glTF 已加载：{}（{} 顶点，{} 三角形，{} mesh，{} node）", path,
                mesh.vertices_.size(), mesh.indices_.size() / 3, data->meshes_count,
                data->nodes_count);
    return mesh;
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
    for (std::size_t node_index = 0; node_index < scene->nodes.count; ++node_index) {
        const ufbx_node* node = scene->nodes.data[node_index];
        const ufbx_mesh* fbx_mesh = node->mesh;
        if (fbx_mesh == nullptr) {
            continue;
        }
        const ufbx_matrix& world = node->geometry_to_world;
        // FBX 的 combined vertex index 在一份 mesh 内唯一，可去重
        std::unordered_map<std::uint32_t, std::uint32_t> unique_vertices;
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
                    mesh.vertices_.push_back(vertex);
                    mesh.indices_.push_back(id);
                }
            }
        }
    }

    generateMissingNormals(mesh);
    validate(mesh, path);
    OW_LOG_INFO("FBX 已加载：{}（{} 顶点，{} 三角形，{} node）", path, mesh.vertices_.size(),
                mesh.indices_.size() / 3, scene->nodes.count);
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

} // namespace ow::gfx
