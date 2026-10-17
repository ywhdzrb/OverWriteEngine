// 水体插件组件：SPH 粒子流体（Position Based Fluids）。
// 粒子在实体局部空间模拟，渲染为每粒子一个 icosahedron 水珠（动态网格）。
// 物理与渲染解耦：resetParticles/stepWater 为纯 CPU 接口，网格只负责显示。

#pragma once

#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"
#include "ow/scene/scene.hpp"

namespace water_plugin {

struct Water final : ow::scene::Component {
    struct Particle {
        glm::vec3 position_{0.0f};
        glm::vec3 velocity_{0.0f};
        glm::vec3 predicted_{0.0f};
        float density_ = 0.0f;
        float lambda_ = 0.0f;
    };

    std::vector<Particle> particles_;

    // 渲染（initializeWater 创建）
    std::shared_ptr<ow::gfx::Mesh> mesh_;
    std::vector<ow::gfx::Vertex> vertices_;

    // 初始水柱（局部坐标）
    glm::vec3 spawn_center_{2.0f, 0.9f, 5.0f};
    int particles_per_axis_ = 7;      // 7^3 = 343 个粒子
    float particle_spacing_ = 0.1f;   // 初始间距
    float render_radius_ = 0.085f;    // 水珠半径（也是地面碰撞半径；加大以融合成连续水面）

    // PBF 参数
    float kernel_radius_ = 0.3f;      // 平滑核半径 h
    float rest_density_ = 1.0f;       // 参考密度（resetParticles 按初始排列自动标定）
    int solver_iterations_ = 2;       // 密度约束迭代次数
    float viscosity_ = 0.06f;         // XSPH 粘性系数
    float gravity_ = -9.81f;
    float max_speed_ = 6.0f;          // 速度钳制（数值安全 + 限制溅射距离）
    float boundary_extent_ = 8.0f;    // 水平边界（±extent）
    float accumulator_ = 0.0f;
};

// 生成初始粒子（水柱排列）并标定参考密度；纯 CPU，不依赖 GPU
void resetParticles(Water& water);

// 创建渲染网格与顶点缓冲；须在渲染前调用一次
void initializeWater(Water& water, ow::rhi::Device& device);

// 推进流体（固定子步，纯 CPU）；渲染网格存在时同步上传顶点
void stepWater(Water& water, float delta_seconds);

} // namespace water_plugin
