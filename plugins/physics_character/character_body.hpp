// 角色控制器组件：胶囊角色（Jolt CharacterVirtual），由 physics_character 插件驱动。
// 约定：
//   - 实体 Transform.position_ = 角色脚底位置（插件每帧写回）
//   - velocity_ 是水平速度（m/s），由游戏逻辑每帧写入；垂直分量由重力/跳跃管理
//   - jump_requested_ 置 true 触发一次跳跃（插件消费后清零）
//   - on_ground_ / velocity_y_ 是插件写出的运行时状态（不参与序列化）

#pragma once

#include <glm/glm.hpp>

#include "ow/scene/scene.hpp"

namespace physics_plugin {

struct CharacterBody final : ow::scene::Component {
    float radius_ = 0.35f;
    float height_ = 1.7f;     // 胶囊总高（含两端半球）
    float jump_speed_ = 4.5f;  // 跳跃初速度（m/s）

    // 输入（游戏逻辑写）
    glm::vec3 velocity_{0.0f};  // 水平速度
    bool jump_requested_ = false;

    // 运行时状态（插件写；不序列化）
    bool on_ground_ = false;
    float velocity_y_ = 0.0f;
};

} // namespace physics_plugin
