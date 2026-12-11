// 水体插件组件：SPH 粒子流体（Position Based Fluids）+ 等值面渲染。
// 粒子在世界坐标模拟（实体保持原点）；渲染经 Surface Nets 从密度场提取连续水面网格。
// 物理与渲染解耦：resetParticles/stepWater 为纯 CPU 接口，网格只负责显示。

#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"
#include "ow/scene/scene.hpp"

namespace ow::physics {
class World;
}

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

    // 渲染（initializeWater 创建）：Surface Nets 等值面网格（容量固定）
    std::shared_ptr<ow::gfx::Mesh> mesh_;
    // 等值面重建缓冲（复用避免每步分配；只存运行时数据）
    std::vector<ow::gfx::Vertex> render_vertices_;
    std::vector<std::uint32_t> render_indices_;
    // 邻域缓存（预测位置；密度约束迭代复用）
    std::vector<std::vector<std::uint32_t>> neighbor_cache_;
    // 求解临时缓冲（复用避免每步分配）
    std::vector<glm::vec3> deltas_;
    std::vector<glm::vec3> velocity_deltas_;
    std::vector<glm::vec3> separations_;

    // 水与刚体交互（插件每帧写入）
    // 水面高度估计（最高粒子 + 半径，平滑；供浮力/示例使用）
    float surface_height_ = 0.0f;
    // 刚体 id → 上一帧是否浸没（入水瞬间触发扰动用）
    std::unordered_map<std::uint32_t, bool> submerged_bodies_;

    // 初始水柱（世界坐标；水体实体建议放在原点）
    glm::vec3 spawn_center_{2.0f, 0.9f, 5.0f};
    int particles_per_axis_ = 10;     // 10^3 = 1000 个粒子
    float particle_spacing_ = 0.1f;   // 初始间距
    float render_radius_ = 0.085f;    // 地面碰撞半径（粒子物理用）

    // PBF 参数
    float kernel_radius_ = 0.3f;      // 平滑核半径 h
    float rest_density_ = 1.0f;       // 参考密度（resetParticles 按初始排列自动标定）
    int solver_iterations_ = 2;       // 密度约束迭代次数
    float viscosity_ = 0.06f;         // XSPH 粘性系数
    float gravity_ = -9.81f;
    float max_speed_ = 6.0f;          // 速度钳制（数值安全 + 限制溅射距离）
    float boundary_extent_ = 1.5f;    // 水平边界半径（以 spawn_center 为中心，±extent）
    int surface_stride_ = 2;          // 每 N 个物理子步重建一次等值面（降低 CPU）
    int surface_tick_ = 0;            // 运行时计数（不序列化）
    float accumulator_ = 0.0f;

    // 等值面渲染参数
    int field_cells_xz_ = 32;         // 采样区域水平 cell 数
    int field_cells_y_ = 16;          // 采样区域垂直 cell 数
    float field_extent_xz_ = 3.2f;    // 采样区域水平边长（以 spawn 中心为基准）
    float field_extent_y_ = 1.6f;     // 采样区域高度
    float iso_threshold_ = 0.45f;     // 等值面阈值（相对 rest_density）
};

// 生成初始粒子（水柱排列）并标定参考密度；纯 CPU，不依赖 GPU
void resetParticles(Water& water);

// 创建渲染网格（Surface Nets 容量缓冲）；须在渲染前调用一次
void initializeWater(Water& water, ow::rhi::Device& device);

// 推进流体（固定子步，纯 CPU）；网格存在时每步后重建等值面并上传
void stepWater(Water& water, float delta_seconds);

// 水与刚体交互：浮力 + 入水阻尼 + 附近粒子扰动（需要物理世界；每帧调用）
void updateBuoyancy(Water& water, ow::physics::World& world, float delta_seconds);

// 查询世界点是否在水体范围内且低于水面估计（margin 同时扩大水平半径与水面高度）。
bool isUnderwater(const Water& water, const glm::vec3& point, float margin = 0.0f) noexcept;

// Surface Nets 等值面生成（纯 CPU，不依赖 GPU）：输出水面网格顶点与三角形索引
void buildSurface(const Water& water, std::vector<ow::gfx::Vertex>& vertices,
                  std::vector<std::uint32_t>& indices);

} // namespace water_plugin
