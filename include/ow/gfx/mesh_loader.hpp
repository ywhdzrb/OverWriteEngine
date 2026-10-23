// 模型加载：OBJ / glTF / GLB / FBX → 引擎顶点/索引数据（纯 CPU，不依赖 GPU）。
// 设计：
//   - 解析层输出 MeshData（与 Mesh 的 GPU 上传解耦），便于单测与后续资产管线复用
//   - 统一顶点格式：位置/法线/UV/顶点色；缺失法线按面法线累加补齐
//   - 多 primitive / 多 mesh 合并为一个网格（材质/贴图暂不拆分，顶点色可承载材质基色）
//   - 坐标约定：FBX 转换为右手系 Y-up、单位米；glTF/OBJ 按原始坐标（均为 Y-up 右手系）
// 依赖：tinyobjloader（OBJ）、cgltf（glTF/GLB）、ufbx（FBX）
// 线程安全：无（解析过程只用局部状态）

#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "ow/gfx/mesh.hpp"

namespace ow::gfx {

struct MeshData {
    std::vector<Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

// 按扩展名分发（.obj / .gltf / .glb / .fbx，大小写不敏感）；失败抛 std::runtime_error
[[nodiscard]] MeshData loadMeshData(std::string_view path);

// 各格式的显式入口（测试/工具用）
[[nodiscard]] MeshData loadObjData(std::string_view path);
[[nodiscard]] MeshData loadGltfData(std::string_view path);
[[nodiscard]] MeshData loadFbxData(std::string_view path);

} // namespace ow::gfx
