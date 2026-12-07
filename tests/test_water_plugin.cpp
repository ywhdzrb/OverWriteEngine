// 水体插件自检（纯 CPU）：SPH/PBF 粒子流体——初始化、重力、地面与防塌缩。
// 不创建渲染网格，完全脱离 GPU。
// 运行方式：ctest --test-dir build --output-on-failure

#include "water_component.hpp"

#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include <unistd.h>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

constexpr float STEP = 1.0f / 60.0f;

float meanHeight(const water_plugin::Water& water) {
    float sum = 0.0f;
    for (const auto& particle : water.particles_) {
        sum += particle.position_.y;
    }
    return sum / static_cast<float>(water.particles_.size());
}

} // namespace

int main() {
    ow::scene::Scene scene;
    const auto pond = scene.createEntity();
    auto& water = scene.getEntity(pond)->add<water_plugin::Water>();

    // 纯 CPU 初始化（不建渲染网格）
    water_plugin::resetParticles(water);
    check(water.particles_.size() == 1000, "初始化 10³ = 1000 个粒子");
    check(water.rest_density_ > 0.0f, "参考密度已按初始排列标定");

    const float initial_mean = meanHeight(water);
    constexpr float INITIAL_SPREAD = 0.7f;  // 初始水柱宽度约 0.6m

    // 1. 重力：1 秒后整体下落
    for (int i = 0; i < 60; ++i) {
        water_plugin::stepWater(water, STEP);
    }
    check(meanHeight(water) < initial_mean - 0.3f, "粒子在重力作用下下落");

    // 2. 落地与摊开：再模拟 4 秒
    for (int i = 0; i < 120; ++i) {
        water_plugin::stepWater(water, STEP);
    }

    float max_spread = 0.0f;
    bool finite = true;
    bool above_ground = true;
    for (const auto& particle : water.particles_) {
        const glm::vec3& p = particle.position_;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
            !std::isfinite(particle.velocity_.x) || !std::isfinite(particle.velocity_.y) ||
            !std::isfinite(particle.velocity_.z)) {
            finite = false;
        }
        if (p.y < water.render_radius_ - 0.02f) {
            above_ground = false;
        }
        max_spread = std::max(max_spread, std::abs(p.x));
    }
    check(finite, "长时间模拟数值有限（无 NaN/Inf）");
    check(above_ground, "粒子不穿透地面");
    check(max_spread > INITIAL_SPREAD, "水柱落地后摊开");

    // 3. 防塌缩：平均最近邻距离（不受个别墙边重叠影响）
    float nearest_sum = 0.0f;
    for (std::size_t i = 0; i < water.particles_.size(); ++i) {
        float nearest = 1e9f;
        for (std::size_t j = 0; j < water.particles_.size(); ++j) {
            if (i == j) {
                continue;
            }
            nearest = std::min(nearest,
                               glm::length(water.particles_[i].position_ -
                                           water.particles_[j].position_));
        }
        nearest_sum += nearest;
    }
    const float average_nearest = nearest_sum / static_cast<float>(water.particles_.size());
    check(average_nearest > 0.03f, "粒子不整体塌缩（平均最近邻距离受约束）");

    // 4. Surface Nets 等值面几何（纯 CPU）
    {
        std::vector<ow::gfx::Vertex> vertices;
        std::vector<std::uint32_t> indices;
        water_plugin::buildSurface(water, vertices, indices);
        check(!vertices.empty(), "等值面应生成顶点");
        check(!indices.empty() && indices.size() % 3 == 0, "等值面应生成完整三角形");
        bool bounds_ok = true;
        for (const auto& vertex : vertices) {
            const glm::vec3& p = vertex.position_;
            if (p.x < water.spawn_center_.x - water.field_extent_xz_ ||
                p.x > water.spawn_center_.x + water.field_extent_xz_ ||
                p.z < water.spawn_center_.z - water.field_extent_xz_ ||
                p.z > water.spawn_center_.z + water.field_extent_xz_ || p.y < -0.5f ||
                p.y > water.field_extent_y_ + 1.0f) {
                bounds_ok = false;
            }
        }
        check(bounds_ok, "等值面顶点应落在采样区域内");
        bool indices_ok = true;
        for (const std::uint32_t index : indices) {
            if (index >= vertices.size()) {
                indices_ok = false;
            }
        }
        check(indices_ok, "三角形索引应在顶点范围内");
    }

    // 组件序列化：参数保存/加载（粒子由调用方 resetParticles 重建）
    {
        ow::scene::Scene scene;
        const auto handle = scene.createEntity();
        water_plugin::Water water;
        water.spawn_center_ = {1.5f, 2.5f, -3.5f};
        water.particles_per_axis_ = 6;
        water.particle_spacing_ = 0.12f;
        water.viscosity_ = 0.123f;
        water.iso_threshold_ = 0.55f;
        water.surface_stride_ = 3;
        scene.getEntity(handle)->add<water_plugin::Water>(water);

        const std::filesystem::path path =
            std::filesystem::temp_directory_path() /
            ("ow_water_serialize_" + std::to_string(::getpid()) + ".json");
        ow::scene::saveSceneFile(scene, path.string());
        ow::scene::Scene loaded;
        ow::scene::loadSceneFile(loaded, path.string());
        bool found = false;
        loaded.forEachEntity([&](ow::life::Handle<ow::scene::Entity>,
                                 const ow::scene::Entity& entity) {
            const auto* restored = entity.get<water_plugin::Water>();
            if (restored == nullptr) {
                return;
            }
            found = true;
            check(restored->spawn_center_ == glm::vec3(1.5f, 2.5f, -3.5f),
                  "Water 序列化 spawn_center");
            check(restored->particles_per_axis_ == 6, "Water 序列化 per_axis");
            check(std::abs(restored->particle_spacing_ - 0.12f) < 1e-6f,
                  "Water 序列化 particle_spacing");
            check(std::abs(restored->viscosity_ - 0.123f) < 1e-6f,
                  "Water 序列化 viscosity");
            check(std::abs(restored->iso_threshold_ - 0.55f) < 1e-6f,
                  "Water 序列化 iso_threshold");
            check(restored->surface_stride_ == 3, "Water 序列化 surface_stride");
            check(restored->particles_.empty(), "加载后粒子为空（等待重建）");
        });
        check(found, "Water 组件已恢复");
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 水体插件自检全部通过（SPH/PBF/序列化）\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
