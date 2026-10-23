// 物理插件组件：刚体（Jolt Physics 驱动）。
// 实体以盒/球/胶囊形刚体参与物理模拟；组件创建后由物理插件接管其变换，
// 不要在外部逐帧修改 Transform（移除组件后恢复自由）。
// dynamic_ = false 时是静态体：用作地面、门框、摆锤支点等锚点。

#pragma once

#include <glm/glm.hpp>

#include "ow/scene/scene.hpp"

namespace physics_plugin {

struct RigidBody final : ow::scene::Component {
    enum class Shape : unsigned char {
        Box,
        Sphere,
        Capsule,
    };

    Shape shape_ = Shape::Box;
    glm::vec3 half_extent_{0.5f};        // Box：半尺寸（米）
    float radius_ = 0.5f;                // Sphere / Capsule 半径
    float half_height_ = 0.5f;           // Capsule 圆柱段半高（总高 = 2*(half_height+radius)）
    glm::vec3 initial_velocity_{0.0f};   // 创建时的初速度
    float restitution_ = 0.2f;           // 反弹系数 [0, 1]
    float friction_ = 0.5f;              // 摩擦系数
    bool gravity_ = true;                // false = 不受重力（漂浮体）
    bool dynamic_ = true;                // false = 静态（锚点/地形）
};

} // namespace physics_plugin
