// 水体插件组件：动态波浪水面。
// 网格顶点由水体插件每帧重算（正弦波叠加 + 高度着色），需要动态网格支持。

#pragma once

#include <memory>
#include <vector>

#include "ow/gfx/mesh.hpp"
#include "ow/scene/scene.hpp"

namespace water_plugin {

struct Water final : ow::scene::Component {
    // 由 initializeWater 填充
    std::shared_ptr<ow::gfx::Mesh> mesh_;
    std::vector<ow::gfx::Vertex> vertices_;

    // 网格参数（initializeWater 之前设置）
    int grid_size_ = 32;    // 每边格数（顶点数 = grid+1 的平方）
    float extent_ = 10.0f;  // 边长

    // 波浪参数
    float wave_amplitude_ = 0.12f;
    float wave_speed_ = 1.4f;
    float time_ = 0.0f;  // 插件维护的相位
};

// 生成动态水面网格与初始顶点；须在渲染前调用一次。
// 使用顺序：add<Water> → 设置参数 → initializeWater → add<MeshComponent>(water.mesh_)
void initializeWater(Water& water, ow::rhi::Device& device);

} // namespace water_plugin
