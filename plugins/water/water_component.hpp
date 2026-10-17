// 水体插件组件：高度场浅水模拟（浅水方程数值求解）。
// 水面网格顶点由高度场驱动；splash/stepWater 为纯 CPU 接口
// （渲染顶点同步在 stepWater 内完成，需先 initializeWater 创建网格）。

#pragma once

#include <memory>
#include <vector>

#include "ow/gfx/mesh.hpp"
#include "ow/scene/scene.hpp"

namespace water_plugin {

struct Water final : ow::scene::Component {
    // 渲染网格（initializeWater 创建）
    std::shared_ptr<ow::gfx::Mesh> mesh_;
    std::vector<ow::gfx::Vertex> vertices_;

    // 网格参数
    int grid_size_ = 32;    // 每边格数（顶点数 = grid+1 的平方）
    float extent_ = 10.0f;  // 边长

    // 浅水参数
    float wave_speed_ = 4.0f;    // 波速（m/s）
    float damping_ = 0.998f;     // 每子步速度阻尼 [0,1)
    float height_scale_ = 2.0f;  // 高度场 → 世界高度（视觉放大）

    // 物理状态：高度场（索引 = z*side+x；边界固定为 0，波在边界反射）
    std::vector<float> height_;
    std::vector<float> height_prev_;
    float accumulator_ = 0.0f;
};

// 生成网格与高度场；须在渲染前调用一次
void initializeWater(Water& water, ow::rhi::Device& device);

// 在局部坐标 (x, z)（相对水体中心，单位米）制造扰动：strength 为正时下压水面
void splash(Water& water, float local_x, float local_z, float strength = 0.15f);

// 推进流体（固定子步积分，纯 CPU）；渲染网格存在时同步上传顶点。
// 物理上等价于浅水波动方程：h_tt = c²∇²h - damping·h_t
void stepWater(Water& water, float delta_seconds);

} // namespace water_plugin
