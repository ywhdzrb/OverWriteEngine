// 地形物理桥：把 gfx::Terrain 高度图转成 Jolt 静态 HeightField 刚体。
// Jolt 的 HeightField 局部坐标是 [0, (samples-1)*spacing]；桥接把刚体放在
// (-size/2, 0, -size/2)，使碰撞范围与 Terrain 的世界坐标 [-size/2, size/2] 对齐。
// 修改高度图后需要销毁/重建刚体（Jolt 静态形状不自动更新）。
#pragma once

#include "ow/gfx/terrain.hpp"
#include "ow/physics/world.hpp"

namespace ow::physics {

// 创建覆盖整块 Terrain 的静态 HeightField；friction/restitution 作用于地形表面。
// Terrain 至少需要 3×3 采样（Jolt 默认 block size 2）。高度图修改后重建刚体。
[[nodiscard]] BodyId createTerrainBody(World& world, const gfx::Terrain& terrain,
                                       float friction = 0.7f, float restitution = 0.0f);

} // namespace ow::physics
