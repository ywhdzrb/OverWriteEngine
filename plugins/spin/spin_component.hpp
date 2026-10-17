// 自动旋转插件组件：绕角速度轴持续旋转。

#pragma once

#include <glm/glm.hpp>

#include "ow/scene/scene.hpp"

namespace spin_plugin {

struct SpinComponent final : ow::scene::Component {
    // 轴 = 方向，模长 = 角速度（弧度/秒）
    glm::vec3 angular_velocity_{0.0f};
};

} // namespace spin_plugin
