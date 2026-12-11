// 程序化世界几何生成（纯 CPU，源自作者的另一原型项目 vulkan-atelier 的场景构建思路）。
// 输出可直接上传的 MeshData：地形高度场、冷杉林、岩石、草簇与湖面圆盘。
// 约束：结果确定性（固定种子）；不依赖 rhi，便于单独测试。

#pragma once

#include <cstddef>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh_loader.hpp"

namespace forest_demo {

// 单棵树的实例：树干/树冠变换 + 变体索引（逐树 LOD 实体用）
struct TreeInstance {
    glm::mat4 trunk_transform_{1.0f};
    glm::mat4 crown_transform_{1.0f};
    int trunk_variant_ = 0;
    int crown_variant_ = 0;
};

struct WorldGeometry {
    ow::gfx::MeshData terrain;
    ow::gfx::MeshData trunks;
    ow::gfx::MeshData crowns;
    // 远距离 LOD：低分段合并网格（近/远两组按相机距离切换可见性）
    ow::gfx::MeshData trunks_lod;
    ow::gfx::MeshData crowns_lod;
    ow::gfx::MeshData rocks;
    ow::gfx::MeshData grass;
    ow::gfx::MeshData water;
    // 逐树实例与变体网格（高模/低模），森林 demo 用 MeshComponent LOD 链
    std::vector<TreeInstance> trees;
    std::vector<ow::gfx::MeshData> trunk_variants;
    std::vector<ow::gfx::MeshData> crown_variants;
    std::vector<ow::gfx::MeshData> trunk_variants_lod;
    std::vector<ow::gfx::MeshData> crown_variants_lod;
    std::size_t terrain_vertices = 0;
    std::size_t tree_count = 0;
    std::size_t rock_count = 0;
    std::size_t grass_count = 0;
};

// terrain_segments：地形每边格子数（288 → 约 8.3 万顶点、每格 2.4m）
[[nodiscard]] WorldGeometry buildWorldGeometry(int terrain_segments = 288);

} // namespace forest_demo
