// 模型加载：OBJ / glTF / GLB / FBX → 引擎顶点/索引数据（纯 CPU，不依赖 GPU）。
// 设计：
//   - 解析层输出 MeshData（与 Mesh 的 GPU 上传解耦），便于单测与后续资产管线复用
//   - 统一顶点格式：位置/法线/UV/顶点色；缺失法线按面法线累加补齐
//   - 多 primitive / 多 mesh 合并为一个网格（材质/贴图暂不拆分，顶点色可承载材质基色）
//   - 坐标约定：FBX 转换为右手系 Y-up、单位米；glTF/OBJ 按原始坐标（均为 Y-up 右手系）
// 依赖：tinyobjloader（OBJ）、cgltf（glTF/GLB）、ufbx（FBX）
// 线程安全：无（解析过程只用局部状态）

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"

struct ufbx_scene;    // 全局作用域前向声明（ufbx 类型）
struct ufbx_material;

namespace ow::gfx {

struct MeshData {
    std::vector<Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
    std::vector<MorphTarget> morphs_;
};

// 模型贴图（行优先，v=0 对应图片顶部）。Rgba8 用于 PNG/JPG；EXR 解码为
// 线性 Rgba16Float（每像素 4 个 half，共 8 字节）。
enum class ModelImageFormat {
    Rgba8,
    Rgba16Float,
};

struct ModelImage {
    std::vector<std::byte> pixels_;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    ModelImageFormat format_ = ModelImageFormat::Rgba8;
};

// glTF 材质（PBR metallic/roughness；读取 base color / normal / ORM / AO / emissive）
struct ModelMaterial {
    std::string name_;
    glm::vec4 base_color_{1.0f, 1.0f, 1.0f, 1.0f};
    float metallic_ = 0.0f;
    float roughness_ = 0.5f;
    float alpha_cutoff_ = 0.0f;   // >0 = MASK（alpha test）
    bool alpha_blend_ = false;    // BLEND（透明 pass）
    bool double_sided_ = false;
    std::shared_ptr<ModelImage> albedo_image_;  // 可空
    std::shared_ptr<ModelImage> normal_image_;  // 可空（切线空间法线，线性）
    // ORM：R=AO、G=roughness、B=metallic（glTF 约定，线性）
    std::shared_ptr<ModelImage> metallic_roughness_image_;
    // 自发光：颜色因子 + 可选贴图（线性颜色；FBX emission_color/emission_map）
    glm::vec3 emissive_color_{0.0f};
    std::shared_ptr<ModelImage> emissive_image_;
    // 环境光遮蔽贴图（FBX pbr.ambient_occlusion；R 通道；可空）
    std::shared_ptr<ModelImage> occlusion_image_;
};

// 子网格：一个 primitive（独立材质）；顶点已应用节点变换/蒙皮
struct SubMeshData {
    MeshData geometry_;
    ModelMaterial material_;
};

// 按扩展名分发（.obj / .gltf / .glb / .fbx，大小写不敏感）；失败抛 std::runtime_error
[[nodiscard]] MeshData loadMeshData(std::string_view path);

// 从 ufbx 场景提取材质（FBX 材质/贴图转换的可复用入口；
// 供 fbx_skeletal_model 与 loadModelParts 的 FBX 分支共用）
[[nodiscard]] ModelMaterial readFbxMaterial(const ufbx_scene* scene,
                                            const ufbx_material* material,
                                            std::string_view model_path);

// 按材质拆分加载（glTF/GLB 按 primitive；OBJ/FBX 单块默认材质），供模型查看器/资产管线使用
[[nodiscard]] std::vector<SubMeshData> loadModelParts(std::string_view path);

// 各格式的显式入口（测试/工具用）
[[nodiscard]] MeshData loadObjData(std::string_view path);
[[nodiscard]] MeshData loadGltfData(std::string_view path);
[[nodiscard]] MeshData loadFbxData(std::string_view path);

} // namespace ow::gfx
