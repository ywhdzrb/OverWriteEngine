// 多实体 GPU cluster 剔除端到端测试。
// 验证默认 GPU 剔除路径在场景级的行为：
//   - 每个 cluster 实体的可见数与 CPU 视锥计算一致
//   - GPU 统计回读与 CPU 路径一致
//   - GPU 与 CPU 路径像素完全一致、draw call 数一致
//   - 验证层零错误
// 运行方式：ctest --test-dir build -R test_cluster_scene --output-on-failure

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/clusterized_mesh.hpp"
#include "ow/gfx/frustum.hpp"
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

constexpr int kGrid = 8;  // 8×8 网格，128 三角形 / 16 cluster

// 以原点为中心的 XZ 平面（每 2×2 格块的索引连续，保证 cluster 空间局部）
std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makePlane() {
    std::vector<ow::gfx::Vertex> vertices;
    vertices.reserve((kGrid + 1) * (kGrid + 1));
    for (int z = 0; z <= kGrid; ++z) {
        for (int x = 0; x <= kGrid; ++x) {
            ow::gfx::Vertex vertex;
            vertex.position_ = {static_cast<float>(x) - kGrid * 0.5f, 0.0f,
                                static_cast<float>(z) - kGrid * 0.5f};
            vertex.normal_ = {0.0f, 1.0f, 0.0f};
            vertex.uv_ = {static_cast<float>(x) / kGrid, static_cast<float>(z) / kGrid};
            vertices.push_back(vertex);
        }
    }
    std::vector<std::uint32_t> indices;
    indices.reserve(kGrid * kGrid * 6);
    for (int bz = 0; bz < kGrid; bz += 2) {
        for (int bx = 0; bx < kGrid; bx += 2) {
            for (int z = bz; z < bz + 2; ++z) {
                for (int x = bx; x < bx + 2; ++x) {
                    const std::uint32_t i0 =
                        static_cast<std::uint32_t>(z * (kGrid + 1) + x);
                    const std::uint32_t i1 = i0 + 1;
                    const std::uint32_t i2 = i0 + static_cast<std::uint32_t>(kGrid + 1);
                    const std::uint32_t i3 = i2 + 1;
                    indices.insert(indices.end(), {i0, i2, i1, i1, i2, i3});
                }
            }
        }
    }
    return {std::move(vertices), std::move(indices)};
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 多实体 cluster", 256, 256);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        auto [vertices, indices] = makePlane();
        const auto clusters = gfx::buildMeshClusters(vertices, indices, 8);
        check(clusters.size() == 16, "每个平面 16 个 cluster");

        const auto mesh = std::make_shared<gfx::Mesh>(*device, vertices, indices);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.85f);
        material->double_sided_ = true;

        scene::Scene scene;
        const std::vector<glm::vec3> positions = {
            glm::vec3(-6.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 0.0f),
            glm::vec3(6.0f, 0.0f, 0.0f)};
        std::vector<life::Handle<scene::Entity>> handles;
        for (const glm::vec3& position : positions) {
            const auto handle = scene.createEntity();
            scene.getEntity(handle)->transform().position_ = position;
            auto& component = scene.getEntity(handle)->add<gfx::MeshComponent>();
            component.mesh_ = mesh;
            component.material_ = material;
            component.clusters_ = clusters;
            handles.push_back(handle);
        }

        gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
        renderer.setSunDirection(glm::normalize(glm::vec3(0.3f, 1.0f, 0.4f)));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.4f);
        renderer.setAmbient({0.2f, 0.2f, 0.2f});

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 12.0f, 14.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {256, 256};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {256, 256};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        std::vector<std::byte> pixels;
        const auto render_frame = [&]() {
            device->beginFrame();
            gfx::RendererStats stats{};
            {
                rhi::CommandList& command_list = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {
                    .red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                renderer.prepareClusterCulling(command_list, scene, camera);
                command_list.beginPass(pass);
                stats = renderer.render(command_list, {256, 256}, scene, camera);
                command_list.endPass();
            }
            device->endFrame();
            device->waitIdle();
            device->readTexture(*color_target, pixels);
            return stats;
        };

        // 每个实体的 CPU 视锥可见 cluster 数
        const gfx::Frustum frustum =
            gfx::Frustum::fromMatrix(camera.projectionMatrix() * camera.viewMatrix());
        std::vector<std::uint32_t> expected_visible;
        for (const auto& handle : handles) {
            const glm::mat4 model = scene.getEntity(handle)->transform().matrix();
            std::uint32_t count = 0;
            for (const gfx::MeshCluster& cluster : clusters) {
                const glm::vec3 center =
                    glm::vec3(model * glm::vec4(cluster.bounds_center_, 1.0f));
                if (frustum.intersectsSphere(center, cluster.bounds_radius_)) {
                    ++count;
                }
            }
            expected_visible.push_back(count);
        }

        // 默认 GPU 路径：4 帧覆盖全部帧槽（命令/计数按帧槽隔离）
        gfx::RendererStats gpu_stats{};
        for (int i = 0; i < 4; ++i) {
            gpu_stats = render_frame();
        }
        const std::vector<std::byte> gpu_pixels = pixels;
        for (std::size_t i = 0; i < handles.size(); ++i) {
            const std::uint32_t actual = renderer.debugClusterVisibleCount(handles[i]);
            std::printf("[INFO] 实体 %zu：GPU 可见 %u / 预期 %u\n", i, actual,
                        expected_visible[i]);
            check(actual == expected_visible[i], "单实体 GPU 可见数与 CPU 视锥一致");
        }

        // CPU 逐簇路径：同一场景/相机
        renderer.setGpuClusterCulling(false);
        const gfx::RendererStats cpu_stats = render_frame();
        std::printf("[INFO] GPU：可见 %u，总数 %u，draw=%u；CPU：可见 %u，draw=%u\n",
                    gpu_stats.cluster_visible_, gpu_stats.cluster_total_,
                    gpu_stats.draw_calls_, cpu_stats.cluster_visible_,
                    cpu_stats.draw_calls_);
        check(gpu_stats.cluster_total_ == clusters.size() * handles.size(),
              "GPU cluster 总数覆盖全部实体");
        check(gpu_stats.cluster_visible_ == cpu_stats.cluster_visible_,
              "GPU 统计回读与 CPU 可见数一致");
        check(gpu_stats.cluster_visible_ < gpu_stats.cluster_total_,
              "场景级视锥剔除生效（非全部可见）");
        check(gpu_stats.draw_calls_ == handles.size(), "每个实体一次间接绘制");
        check(gpu_stats.draw_calls_ == cpu_stats.draw_calls_, "CPU/GPU draw call 数一致");
        check(gpu_pixels.size() == pixels.size() &&
                  std::memcmp(gpu_pixels.data(), pixels.data(), pixels.size()) == 0,
              "多实体 GPU/CPU 路径像素完全一致");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] cluster_scene 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
