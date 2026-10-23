// 触发区域组件：盒形传感器，每帧更新自身是否被任何刚体/角色占据。
// 用途：机关、检查点、区域检测（具体反应由游戏逻辑读取 occupied_ 决定）。
// 注意：只统计带 user_data 的物理对象（普通刚体与角色）；地面/静态锚点不计入。

#pragma once

#include <glm/glm.hpp>

#include "ow/scene/scene.hpp"

namespace physics_plugin {

struct TriggerBox final : ow::scene::Component {
    glm::vec3 half_extent_{1.0f};  // 盒形半尺寸（米）
    // 运行时状态（由插件每帧写入；不参与序列化）
    bool occupied_ = false;
    int overlap_count_ = 0;
};

} // namespace physics_plugin
