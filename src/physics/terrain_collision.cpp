// 地形物理桥实现：高度采样 + 间距转 Jolt HeightFieldShapeSettings。
#include "ow/physics/terrain_collision.hpp"

#include <algorithm>

#include "ow/log.hpp"

namespace ow::physics {

BodyId createTerrainBody(World& world, const gfx::Terrain& terrain, float friction,
                         float restitution) {
    if (terrain.resolution() < 3U || terrain.size() <= 0.0f) {
        OW_LOG_WARN("地形 HeightField 需要至少 3×3 采样（当前 {}）", terrain.resolution());
        return {};
    }
    const std::uint32_t samples = terrain.resolution();
    const float spacing = terrain.size() / static_cast<float>(samples - 1U);
    BodyDesc desc{};
    desc.shape_.type_ = ShapeType::HeightField;
    desc.shape_.height_samples_ = samples;
    desc.shape_.heights_.assign(terrain.heights().begin(), terrain.heights().end());
    desc.shape_.height_scale_ = {spacing, 1.0f, spacing};
    // Jolt 局部高度场从 0 开始，刚体平移半块使世界范围 [-size/2, +size/2]
    desc.position_ = glm::vec3(-terrain.size() * 0.5f, 0.0f, -terrain.size() * 0.5f);
    desc.rotation_ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    desc.dynamic_ = false;
    desc.friction_ = std::max(friction, 0.0f);
    desc.restitution_ = std::clamp(restitution, 0.0f, 1.0f);
    desc.gravity_ = false;
    return world.createBody(desc);
}

} // namespace ow::physics
