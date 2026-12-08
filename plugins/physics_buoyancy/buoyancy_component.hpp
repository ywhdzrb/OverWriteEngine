// 浮力插件：对已有刚体施加水面浮力与流体阻尼。
// 刚体由物理插件创建（user_data = 实体键）；本插件不拥有刚体。

#pragma once

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

namespace physics_buoyancy {

// 物理 step 之前调用：为带 BuoyancyComponent 的实体刚体施加浮力/阻尼。
void update(ow::physics::World& world, ow::scene::Scene& scene);

struct BuoyancyComponent final : ow::scene::Component {
    // 世界空间水面高度（沿 +Y）
    float water_level_ = 0.0f;
    // 流体密度（kg/m³）；水 = 1000
    float fluid_density_ = 1000.0f;
    // 物体包围盒半尺寸（用于排水体积估算）
    glm::vec3 half_extent_{0.5f};
    // 线性/角阻尼（1/s）
    float linear_drag_ = 1.5f;
    float angular_drag_ = 0.8f;
    // 排水体积缩放（>1 更容易浮起）
    float volume_scale_ = 1.0f;
};

} // namespace physics_buoyancy
