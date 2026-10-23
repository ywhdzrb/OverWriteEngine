// 物理关节组件：把两个刚体（或刚体与世界锚点）连接成约束。
// 约定：
//   - other_ 为无效句柄时，另一端固定在世界坐标 other_anchor_ 处（自动创建静态锚点）
//   - 锚点在创建约束时按"实体局部坐标"换算成世界坐标，之后不随实体移动
//   - 修改组件参数会触发约束重建（插件按字段哈希检测）
// 组件创建后由 physics_joints 插件接管；实体两端必须有 physics_body 刚体。

#pragma once

#include <cstdint>

#include <glm/glm.hpp>

#include "ow/scene/scene.hpp"

namespace physics_plugin {

// 绳/链：两点距离限制在 [min_distance_, max_distance_]
struct DistanceJoint final : ow::scene::Component {
    ow::life::Handle<ow::scene::Entity> other_{};  // 另一端实体（无效 = 世界锚点）
    glm::vec3 anchor_{0.0f};        // 本实体局部锚点
    glm::vec3 other_anchor_{0.0f};  // 另一端局部锚点；other_ 无效时是世界坐标
    float min_distance_ = 0.0f;
    float max_distance_ = 2.0f;
};

// 铰链：只允许绕 axis_ 旋转，可限制角度（度）
struct HingeJoint final : ow::scene::Component {
    ow::life::Handle<ow::scene::Entity> other_{};
    glm::vec3 anchor_{0.0f};        // 本实体局部锚点
    glm::vec3 other_anchor_{0.0f};  // 另一端局部锚点；other_ 无效时是世界坐标
    glm::vec3 axis_{0.0f, 1.0f, 0.0f};  // 本实体局部旋转轴
    float min_angle_degrees_ = -180.0f;
    float max_angle_degrees_ = 180.0f;
};

} // namespace physics_plugin
