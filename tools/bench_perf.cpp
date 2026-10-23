// 性能基线工具（非测试）：场景容器与水体 SPH 的 CPU 耗时。
// 运行：./build/ow_bench_perf
// 用途：改动前/后对比，避免凭感觉优化。

#include <ow/gfx/mesh_component.hpp>
#include <ow/scene/scene.hpp>

#include "water_component.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

namespace {

double milliseconds(std::chrono::steady_clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

struct Timing {
    double min_ = 0.0;
    double avg_ = 0.0;
    double max_ = 0.0;
};

template <typename F>
Timing measure(int iterations, F&& action) {
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(iterations));
    for (int i = 0; i < iterations; ++i) {
        const auto begin = std::chrono::steady_clock::now();
        action();
        const auto end = std::chrono::steady_clock::now();
        samples.push_back(milliseconds(end - begin));
    }
    double sum = 0.0;
    for (const double sample : samples) {
        sum += sample;
    }
    return {*std::min_element(samples.begin(), samples.end()),
            sum / static_cast<double>(samples.size()),
            *std::max_element(samples.begin(), samples.end())};
}

} // namespace

int main() {
    std::printf("=== OverWriteEngine 性能基线 ===\n");

    // 1. 场景：10000 实体（一半带组件），遍历 + 组件查询
    {
        constexpr int ENTITY_COUNT = 10000;
        ow::scene::Scene scene;
        std::vector<ow::life::Handle<ow::scene::Entity>> handles;
        handles.reserve(ENTITY_COUNT);
        for (int i = 0; i < ENTITY_COUNT; ++i) {
            const auto handle = scene.createEntity();
            handles.push_back(handle);
            if (i % 2 == 0) {
                scene.getEntity(handle)->add<ow::gfx::MeshComponent>();
            }
        }

        const Timing timing = measure(50, [&]() {
            std::size_t visible = 0;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                if (entity.get<ow::gfx::MeshComponent>() != nullptr) {
                    ++visible;
                }
            });
            if (visible == 0) {
                std::printf("unexpected\n");
            }
        });
        std::printf("场景遍历+组件查询（%d 实体）：avg %.3f ms（min %.3f / max %.3f）\n",
                    ENTITY_COUNT, timing.avg_, timing.min_, timing.max_);

        // 单实体组件 get/add 热路径
        ow::scene::Entity entity;
        const Timing component_timing = measure(1000, [&]() {
            for (int i = 0; i < 1000; ++i) {
                (void)entity.get<ow::gfx::MeshComponent>();
            }
        });
        std::printf("组件 get ×1000：avg %.4f ms\n", component_timing.avg_);
    }

    // 2. 水体 SPH：稳定水面上的物理步与等值面重建
    {
        water_plugin::Water water;
        water.particles_per_axis_ = 10;
        water_plugin::resetParticles(water);

        // 预热：落到池底并稳定（无渲染网格 → 只测模拟）
        for (int i = 0; i < 300; ++i) {
            water_plugin::stepWater(water, 1.0f / 60.0f);
        }

        const Timing simulate = measure(60, [&]() {
            water_plugin::stepWater(water, 1.0f / 60.0f);
        });
        std::printf("水体模拟步（%zu 粒子）：avg %.3f ms（min %.3f / max %.3f）\n",
                    water.particles_.size(), simulate.avg_, simulate.min_, simulate.max_);

        std::vector<ow::gfx::Vertex> vertices;
        std::vector<std::uint32_t> indices;
        const Timing surface = measure(30, [&]() {
            water_plugin::buildSurface(water, vertices, indices);
        });
        std::printf("Surface Nets 重建（%zu 顶点 / %zu 索引）：avg %.3f ms（min %.3f / max "
                    "%.3f）\n",
                    vertices.size(), indices.size(), surface.avg_, surface.min_, surface.max_);
    }

    return 0;
}
