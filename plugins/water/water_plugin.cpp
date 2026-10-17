// 水体模拟插件：驱动水面实体的波浪动画。
// 组件：water_plugin::Water（见 water_component.hpp）。
// 实现：每组正弦波按时间推进，逐顶点更新高度与颜色（波峰亮、波谷暗），
//       经动态网格上传。水面朝 +Y，绕序与引擎其它朝上面一致。
// 说明：当前为视觉波浪（不参与碰撞/浮力）；浮力与流体求解待物理系统升级时扩展。

#include "water_component.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>

namespace water_plugin {
namespace {

// 两组异向正弦叠加（返回值归一化到 [-1, 1]）
float waveHeight(float x, float z, float time) {
    return std::sin(x * 1.3f + time * 2.1f) * 0.5f + std::sin(z * 1.7f + time * 1.7f) * 0.5f;
}

} // namespace

void initializeWater(Water& water, ow::rhi::Device& device) {
    const int side = water.grid_size_ + 1;
    const float half = water.extent_ * 0.5f;
    const float step = water.extent_ / static_cast<float>(water.grid_size_);

    // 顶点网格（共享角点）：初始为平静水面
    water.vertices_.resize(static_cast<std::size_t>(side) * side);
    for (int z = 0; z < side; ++z) {
        for (int x = 0; x < side; ++x) {
            auto& vertex = water.vertices_[static_cast<std::size_t>(z * side + x)];
            vertex.position_ = {-half + static_cast<float>(x) * step, 0.0f,
                                -half + static_cast<float>(z) * step};
            vertex.color_ = {0.15f, 0.4f, 0.65f};
        }
    }

    // 索引：朝 +Y 的绕序（与棋盘地面一致）
    std::vector<std::uint32_t> indices;
    indices.reserve(static_cast<std::size_t>(water.grid_size_) *
                    static_cast<std::size_t>(water.grid_size_) * 6U);
    for (int z = 0; z < water.grid_size_; ++z) {
        for (int x = 0; x < water.grid_size_; ++x) {
            const std::uint32_t a = static_cast<std::uint32_t>(z * side + x);
            const std::uint32_t b = a + 1;
            const std::uint32_t c = a + static_cast<std::uint32_t>(side);
            const std::uint32_t d = c + 1;
            indices.insert(indices.end(), {c, d, b, c, b, a});
        }
    }

    water.mesh_ = ow::gfx::Mesh::createDynamic(device, water.vertices_, indices);
    OW_LOG_INFO("[water] 水面网格已创建：{}×{} 格，边长 {:.1f}m", water.grid_size_,
                water.grid_size_, water.extent_);
}

} // namespace water_plugin

namespace {

struct WaterModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] 水体模拟启动");
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr) {
            return;
        }
        context.scene->forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                auto* water = entity.get<water_plugin::Water>();
                if (water == nullptr || water->mesh_ == nullptr) {
                    return;
                }
                water->time_ += delta_seconds * water->wave_speed_;
                updateSurface(*water);
            });
    }

    void onStop(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] 水体模拟关闭");
    }

private:
    static void updateSurface(water_plugin::Water& water) {
        const int side = water.grid_size_ + 1;
        const float half = water.extent_ * 0.5f;
        const float step = water.extent_ / static_cast<float>(water.grid_size_);

        for (int z = 0; z < side; ++z) {
            for (int x = 0; x < side; ++x) {
                const float px = -half + static_cast<float>(x) * step;
                const float pz = -half + static_cast<float>(z) * step;
                const float wave = water_plugin::waveHeight(px, pz, water.time_);
                const float height = wave * water.wave_amplitude_;

                auto& vertex = water.vertices_[static_cast<std::size_t>(z * side + x)];
                vertex.position_ = {px, height, pz};

                // 高度着色：波谷深蓝 → 波峰亮青（线性空间）
                const float level = wave * 0.5f + 0.5f;  // 0..1
                vertex.color_ = {0.10f + 0.15f * level, 0.35f + 0.30f * level,
                                 0.60f + 0.30f * level};
            }
        }
        water.mesh_->updateVertices(water.vertices_);
    }
};

} // namespace

OW_PLUGIN(water, WaterModule);
OW_REGISTER_COMPONENT(water, water_plugin::Water);
