// 子网格级 cluster：GPU 剔除 + 间接绘制与 CPU 路径像素一致。
// 运行方式：ctest --test-dir build -R test_submesh_cluster --output-on-failure

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/clusterized_mesh.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 子网格 cluster", 256, 256);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 4 个独立小四边形（索引连续）：每个四边形一个局部 cluster 球
        std::vector<gfx::Vertex> vertices;
        std::vector<std::uint32_t> indices;
        for (const float cx : {-12.0f, -4.0f, 4.0f, 12.0f}) {
            const auto base = static_cast<std::uint32_t>(vertices.size());
            vertices.push_back({{cx - 1.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f},
                                {1.0f, 1.0f, 1.0f}});
            vertices.push_back({{cx + 1.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f},
                                {1.0f, 1.0f, 1.0f}});
            vertices.push_back({{cx + 1.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f},
                                {1.0f, 1.0f, 1.0f}});
            vertices.push_back({{cx - 1.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f},
                                {1.0f, 1.0f, 1.0f}});
            indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2,
                                           base + 3});
        }
        const auto mesh = std::make_shared<gfx::Mesh>(*device, vertices, indices);
        std::vector<gfx::MeshCluster> clusters =
            gfx::buildMeshClusters(vertices, indices, 2);
        check(clusters.size() == 4, "网格切分为 4 个 cluster");

        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.8f);
        material->specular_ = 0.0f;

        scene::Scene scene;
        const auto handle = scene.createEntity();
        auto& component = scene.getEntity(handle)->add<gfx::MeshComponent>();
        component.mesh_ = mesh;
        component.material_ = material;
        gfx::MeshComponent::SubMesh submesh;
        submesh.mesh_ = mesh;
        submesh.material_ = material;
        submesh.clusters_ = clusters;
        component.submeshes_.push_back(submesh);

        gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
        renderer.setSunDirection(glm::vec3(0.0f, 0.0f, 1.0f));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.4f);
        renderer.setAmbient({0.2f, 0.2f, 0.2f});
        renderer.setGpuClusterCulling(true);

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {256, 256};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {256, 256};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 12.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        const auto render = [&]() {
            device->beginFrame();
            gfx::RendererStats stats{};
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                // GPU cluster 剔除 dispatch 必须在渲染 pass 之前
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                renderer.prepareClusterCulling(cmd, scene, camera);
                cmd.beginPass(pass);
                stats = renderer.render(cmd, {256, 256}, scene, camera);
                cmd.endPass();
            }
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> pixels;
            device->readTexture(*color_target, pixels);
            return std::make_pair(stats, pixels);
        };

        const auto [gpu_stats, gpu_pixels] = render();
        const std::uint32_t gpu_visible = renderer.debugClusterVisibleCount(handle, 0);
        std::printf("[INFO] GPU cluster：total=%u visible=%u gpu_readback=%u draw=%u\n",
                    gpu_stats.cluster_total_, gpu_stats.cluster_visible_, gpu_visible,
                    gpu_stats.draw_calls_);
        check(gpu_stats.cluster_total_ == 4, "子网格 cluster 总数 4");
        check(gpu_visible > 0 && gpu_visible < 4, "子网格 cluster 视锥剔除生效");
        check(gpu_stats.draw_calls_ == 1, "子网格单次间接绘制");

        renderer.setGpuClusterCulling(false);
        const auto [cpu_stats, cpu_pixels] = render();
        check(cpu_stats.cluster_visible_ == gpu_visible,
              "CPU/GPU 可见 cluster 数一致");
        check(gpu_pixels.size() == cpu_pixels.size() &&
                  std::memcmp(gpu_pixels.data(), cpu_pixels.data(), gpu_pixels.size()) == 0,
              "CPU/GPU 子网格 cluster 像素一致");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] submesh_cluster 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
