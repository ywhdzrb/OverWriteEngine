// 物理插件查询接口：供示例/游戏做相机与角色碰撞。
// 依赖物理插件已启动；未启动时查询返回 false。

#pragma once

#include <glm/glm.hpp>

namespace physics_plugin {

// 球体与场景刚体（静态/动态）是否重叠（世界空间）
[[nodiscard]] bool overlapSphere(const glm::vec3& center, float radius);

} // namespace physics_plugin
