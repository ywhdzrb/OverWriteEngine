// 水体模拟插件：高度场浅水方程数值求解。
// 组件：water_plugin::Water（见 water_component.hpp）。
// 实现：波动方程 h_tt = c²∇²h - damping·h_t 的显式中心差分积分
//       （二阶时间 + 五点拉普拉斯），边界固定为 0 产生反射；
//       高度场逐帧同步到动态网格顶点（波谷深蓝、波峰亮青）。
// 说明：这是浅水近似（单层高度场），能表现波传播/干涉/边界反射；
//       更重的 SPH 粒子流体需要粒子系统与点渲染支持，暂不引入。

#include "water_component.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>

namespace water_plugin {
namespace {

// 高度 → 顶点颜色（波谷深蓝、波峰亮青，线性空间）
glm::vec3 heightColor(float world_height) {
    const float level = std::clamp(world_height * 3.0f * 0.5f + 0.5f, 0.0f, 1.0f);
    return {0.10f + 0.15f * level, 0.35f + 0.30f * level, 0.60f + 0.30f * level};
}

// 波动方程显式积分一步（双缓冲交换）
void integrate(Water& water, float dt) {
    const int side = water.grid_size_ + 1;
    const float spacing = water.extent_ / static_cast<float>(water.grid_size_);
    const float c2 = water.wave_speed_ * water.wave_speed_;
    const float inv_spacing2 = 1.0f / (spacing * spacing);
    const float damp = 1.0f - water.damping_;

    auto& height = water.height_;
    auto& height_prev = water.height_prev_;

    for (int z = 1; z < side - 1; ++z) {
        for (int x = 1; x < side - 1; ++x) {
            const std::size_t index = static_cast<std::size_t>(z) * static_cast<std::size_t>(side) +
                                      static_cast<std::size_t>(x);
            const float laplacian = (height[index - 1] + height[index + 1] +
                                     height[index - static_cast<std::size_t>(side)] +
                                     height[index + static_cast<std::size_t>(side)] -
                                     4.0f * height[index]) *
                                    inv_spacing2;
            const float next = 2.0f * height[index] - height_prev[index] +
                               c2 * laplacian * dt * dt -
                               damp * (height[index] - height_prev[index]);
            height_prev[index] = next;
        }
    }
    std::swap(height, height_prev);
}

// 高度场 → 渲染顶点（无网格时跳过，便于纯 CPU 测试）
void syncVertices(Water& water) {
    if (water.mesh_ == nullptr) {
        return;
    }
    const int side = water.grid_size_ + 1;
    for (int z = 0; z < side; ++z) {
        for (int x = 0; x < side; ++x) {
            const std::size_t index = static_cast<std::size_t>(z) * static_cast<std::size_t>(side) +
                                      static_cast<std::size_t>(x);
            auto& vertex = water.vertices_[index];
            const float world_height = water.height_[index] * water.height_scale_;
            vertex.position_.y = world_height;
            vertex.color_ = heightColor(world_height);
        }
    }
    water.mesh_->updateVertices(water.vertices_);
}

} // namespace

void initializeWater(Water& water, ow::rhi::Device& device) {
    const int side = water.grid_size_ + 1;
    const float half = water.extent_ * 0.5f;
    const float step = water.extent_ / static_cast<float>(water.grid_size_);

    water.vertices_.resize(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));
    for (int z = 0; z < side; ++z) {
        for (int x = 0; x < side; ++x) {
            auto& vertex = water.vertices_[static_cast<std::size_t>(z) * static_cast<std::size_t>(side) +
                                           static_cast<std::size_t>(x)];
            vertex.position_ = {-half + static_cast<float>(x) * step, 0.0f,
                                -half + static_cast<float>(z) * step};
            vertex.color_ = heightColor(0.0f);
        }
    }

    water.height_.assign(water.vertices_.size(), 0.0f);
    water.height_prev_.assign(water.vertices_.size(), 0.0f);
    water.accumulator_ = 0.0f;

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

void splash(Water& water, float local_x, float local_z, float strength) {
    if (water.height_.empty()) {
        return;
    }
    const int side = water.grid_size_ + 1;
    const float half = water.extent_ * 0.5f;
    const float spacing = water.extent_ / static_cast<float>(water.grid_size_);

    const int center_x =
        std::clamp(static_cast<int>((local_x + half) / spacing), 1, side - 2);
    const int center_z =
        std::clamp(static_cast<int>((local_z + half) / spacing), 1, side - 2);

    // 高斯形凹陷（半径约两格）
    const float radius = spacing * 1.5f;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int x = center_x + dx;
            const int z = center_z + dz;
            if (x <= 0 || x >= side - 1 || z <= 0 || z >= side - 1) {
                continue;
            }
            const float distance2 =
                static_cast<float>(dx * dx + dz * dz) * spacing * spacing;
            water.height_[static_cast<std::size_t>(z) * static_cast<std::size_t>(side) +
                          static_cast<std::size_t>(x)] -=
                strength * std::exp(-distance2 / (radius * radius));
        }
    }
}

void stepWater(Water& water, float delta_seconds) {
    if (water.height_.empty()) {
        return;
    }
    constexpr float SUBSTEP = 1.0f / 120.0f;
    water.accumulator_ += delta_seconds;
    int steps = 0;
    while (water.accumulator_ >= SUBSTEP && steps < 4) {
        integrate(water, SUBSTEP);
        water.accumulator_ -= SUBSTEP;
        ++steps;
    }
    if (steps > 0) {
        syncVertices(water);
    }
}

} // namespace water_plugin

namespace {

struct WaterModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] 高度场浅水模拟启动");
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr) {
            return;
        }
        context.scene->forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                auto* water = entity.get<water_plugin::Water>();
                if (water == nullptr) {
                    return;
                }
                water_plugin::stepWater(*water, delta_seconds);
            });
    }

    void onStop(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[water] 水体模拟关闭");
    }
};

} // namespace

OW_PLUGIN(water, WaterModule);
OW_REGISTER_COMPONENT(water, water_plugin::Water);
