// 物理插件组件：刚体。
// 最小实现：仅 y 轴重力 + 地面平面碰撞（无形状间碰撞；Jolt 级物理留待后续）。

#pragma once

#include <glm/glm.hpp>

#include "ow/scene/scene.hpp"

namespace physics_plugin {

struct RigidBody final : ow::scene::Component {
    glm::vec3 velocity_{0.0f};
    float restitution_ = 0.35f;   // 反弹系数（0 = 完全不弹）
    float ground_height_ = 0.0f;  // 静止时质心高度（通常为半高）
    bool gravity_ = true;
};

} // namespace physics_plugin
