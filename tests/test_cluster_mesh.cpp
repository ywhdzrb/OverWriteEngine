// 虚拟几何（cluster 层级阶段 1）验证：cluster 化网格经逐 cluster 视锥剔除后
// 用间接绘制提交。断言：
//   - cluster 路径与普通网格路径像素完全一致（同一几何/材质/相机）
//   - 全部可见时一次间接绘制；相机移近后只提交视锥内 cluster
//   - 视锥外 cluster 被剔除而像素不变（被剔除部分本就在视锥外）
// 运行方式：ctest --test-dir build -R test_cluster_mesh --output-on-failure
// 依赖：显示环境（Vulkan 离屏渲染），无显示自动 SKIP。

#include <cstdio>
#include <cstring>
#include <memory>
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

constexpr int kGrid = 8;  // 8×8 网格（128 三角形）

// 生成 XZ 平面网格：共享顶点，每格两个三角形
std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makePlane() {
    std::vector<ow::gfx::Vertex> vertices;
    vertices.reserve((kGrid + 1) * (kGrid + 1));
    for (int z = 0; z <= kGrid; ++z) {
        for (int x = 0; x <= kGrid; ++x) {
            ow::gfx::Vertex vertex;
            vertex.position_ = {static_cast<float>(x), 0.0f, static_cast<float>(z)};
            vertex.normal_ = {0.0f, 1.0f, 0.0f};
            vertex.uv_ = {static_cast<float>(x) / kGrid, static_cast<float>(z) / kGrid};
            vertices.push_back(vertex);
        }
    }
    std::vector<std::uint32_t> indices;
    indices.reserve(kGrid * kGrid * 6);
    // 按 2×2 格块输出索引：每 8 个三角形（4 格）在空间上相邻，
    // 使按索引切分的 cluster 包围球紧凑（剔除粒度真实）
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
        gfx::Window window("OW cluster 网格测试", 128, 128);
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
        check(clusters.size() == 16, "128 三角形按 8/簇拆成 16 个空间局部 cluster");

        const auto mesh = std::make_shared<gfx::Mesh>(*device, vertices, indices);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.9f);
        material->double_sided_ = true;  // 避免俯视时的绕序问题

        scene::Scene scene;
        const auto handle = scene.createEntity();
        scene::Entity* entity = scene.getEntity(handle);
        entity->add<gfx::MeshComponent>(mesh, material, "plane", "mat");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.5f);
        renderer.setSunDirection({0.3f, -1.0f, 0.2f});
        renderer.setAmbient({0.4f, 0.4f, 0.4f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {128, 128};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {128, 128};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        std::vector<std::byte> pixels;
        const auto render_frame = [&](bool generate_hzb = false) {
            device->beginFrame();
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            const gfx::RendererStats stats =
                renderer.render(device->commandList(), {128, 128}, scene, camera);
            device->commandList().endPass();
            if (generate_hzb) {
                renderer.generateClusterHzb(device->commandList(), *depth_target, {128, 128});
            }
            device->endFrame();
            device->waitIdle();
            return stats;
        };

        // 相机：斜俯视整个平面（中心 4,0,4）
        camera.setPosition({4.0f, 12.0f, 12.0f});
        camera.setTarget({4.0f, 0.0f, 4.0f});

        // 先用 CPU 逐簇路径建立像素/统计基准
        renderer.setGpuClusterCulling(false);

        // 1. 普通网格路径（clusters_ 为空）
        render_frame();
        device->readTexture(*color_target, pixels);
        std::vector<std::byte> normal_pixels = pixels;

        // 2. cluster 路径（同一网格 + cluster 索引区间）
        entity->get<gfx::MeshComponent>()->clusters_ = clusters;
        const gfx::RendererStats cluster_stats = render_frame();
        device->readTexture(*color_target, pixels);

        check(cluster_stats.cluster_total_ == 16, "cluster 总数统计");
        check(cluster_stats.cluster_visible_ == 16, "全部 cluster 在视锥内");
        check(cluster_stats.draw_calls_ == 1, "16 个 cluster 一次间接绘制");
        check(cluster_stats.opaque_ == 1, "cluster 实体按一个绘制项统计");
        check(pixels.size() == normal_pixels.size() &&
                  std::memcmp(pixels.data(), normal_pixels.data(), pixels.size()) == 0,
              "cluster 路径与普通路径像素完全一致");

        // 3. 相机靠近平面边缘：部分 cluster 出视锥，像素仍与普通路径一致
        camera.setPosition({4.0f, 3.5f, 5.5f});
        camera.setTarget({4.0f, 0.0f, 4.0f});
        render_frame();
        device->readTexture(*color_target, pixels);
        normal_pixels = pixels;  // 普通路径（clusters_ 仍在，改用清除后渲染做对照）

        // 先清空 clusters_ 渲染普通路径作为对照
        entity->get<gfx::MeshComponent>()->clusters_.clear();
        render_frame();
        device->readTexture(*color_target, normal_pixels);
        // 再恢复 cluster 路径
        entity->get<gfx::MeshComponent>()->clusters_ = clusters;
        const gfx::RendererStats near_stats = render_frame();
        device->readTexture(*color_target, pixels);

        check(near_stats.cluster_visible_ >= 1 && near_stats.cluster_visible_ < 16,
              "靠近后部分 cluster 被视锥剔除");
        check(pixels.size() == normal_pixels.size() &&
                  std::memcmp(pixels.data(), normal_pixels.data(), pixels.size()) == 0,
              "剔除后像素与普通路径一致（剔除的 cluster 本不可见）");

        // 3.5 GPU 剔除路径：计数与 CPU 视锥预期一致，像素与 CPU 路径完全一致
        {
            const gfx::Frustum near_frustum =
                gfx::Frustum::fromMatrix(camera.projectionMatrix() * camera.viewMatrix());
            std::uint32_t expected_visible = 0;
            for (const gfx::MeshCluster& cluster : clusters) {
                if (near_frustum.intersectsSphere(cluster.bounds_center_,
                                                  cluster.bounds_radius_)) {
                    ++expected_visible;
                }
            }
            renderer.setGpuClusterCulling(true);
            gfx::RendererStats gpu_stats{};
            for (int i = 0; i < 4; ++i) {
                gpu_stats = render_frame();
            }
            device->readTexture(*color_target, pixels);
            check(renderer.debugClusterVisibleCount(handle) == expected_visible,
                  "GPU 剔除计数与 CPU 视锥预期一致");
            check(gpu_stats.cluster_visible_ == expected_visible,
                  "GPU 统计回读上一帧可见 cluster 数");
            check(pixels.size() == normal_pixels.size() &&
                      std::memcmp(pixels.data(), normal_pixels.data(), pixels.size()) == 0,
                  "GPU 剔除路径与 CPU 路径像素完全一致");
        }

        // 3.5b 回归：相机位于 -Z 看向 +Z 时 VP 对角项为负。
        // 早期实现用 view_projection 对角项换算屏幕半径，负半径使 HZB 采样
        // 区间反向、循环不执行，max_depth 保持 0，所有 cluster 被误判遮挡。
        {
            camera.setPosition({4.0f, 12.0f, -4.0f});
            camera.setTarget({4.0f, 0.0f, 4.0f});
            const glm::mat4 vp = camera.projectionMatrix() * camera.viewMatrix();
            check(vp[0][0] < 0.0f || vp[1][1] < 0.0f, "回归视角：VP 对角项为负");

            // CPU 基准
            renderer.setGpuClusterCulling(false);
            render_frame();
            device->readTexture(*color_target, pixels);
            const std::vector<std::byte> cpu_pixels = pixels;

            // GPU 剔除
            renderer.setGpuClusterCulling(true);
            gfx::RendererStats gpu_stats{};
            for (int i = 0; i < 4; ++i) {
                gpu_stats = render_frame();
            }
            device->readTexture(*color_target, pixels);

            const gfx::Frustum frustum = gfx::Frustum::fromMatrix(vp);
            std::uint32_t expected_visible = 0;
            for (const gfx::MeshCluster& cluster : clusters) {
                if (frustum.intersectsSphere(cluster.bounds_center_,
                                             cluster.bounds_radius_)) {
                    ++expected_visible;
                }
            }
            check(expected_visible > 0, "回归视角：CPU 视锥可见 cluster 非零");
            check(renderer.debugClusterVisibleCount(handle) == expected_visible,
                  "回归视角：GPU 计数与 CPU 一致");
            check(pixels.size() == cpu_pixels.size() &&
                      std::memcmp(pixels.data(), cpu_pixels.data(), pixels.size()) == 0,
                  "回归视角：GPU 与 CPU 像素完全一致");
        }

        // 3.6 HZB 遮挡剔除：在相机与 cluster 平面之间放遮挡平面，
        //     生成 HZB 后 cluster 应被遮挡剔除，且画面与剔除前一致（本来不可见）
        {
            auto occluder_mesh = gfx::Mesh::createPlane(*device, 20.0f);
            auto occluder_material = std::make_shared<gfx::Material>();
            occluder_material->base_color_ = glm::vec3(0.5f);
            const auto occluder_handle = scene.createEntity();
            scene::Entity* occluder = scene.getEntity(occluder_handle);
            occluder->transform().position_ = glm::vec3(4.0f, 10.0f, 4.0f);
            occluder->add<gfx::MeshComponent>(occluder_mesh, occluder_material, "plane",
                                              "occluder");

            // 恢复全景相机（16 个 cluster 都在视锥内）
            camera.setPosition({4.0f, 12.0f, 12.0f});
            camera.setTarget({4.0f, 0.0f, 4.0f});
            render_frame();
            const std::uint32_t count_all = renderer.debugClusterVisibleCount(handle);
            check(count_all == 16, "HZB 遮挡前：cluster 全部可见");

            // 第一帧生成 HZB（含遮挡平面深度），下一帧剔除才会使用
            render_frame(true);
            render_frame();
            const std::uint32_t count_occluded = renderer.debugClusterVisibleCount(handle);
            device->readTexture(*color_target, pixels);
            const std::vector<std::byte> occluded_pixels = pixels;

            // 移除 cluster 实体后再渲染（纯遮挡平面），用于像素对照
            entity->setVisible(false);
            render_frame();
            device->readTexture(*color_target, normal_pixels);
            entity->setVisible(true);

            std::printf("[INFO] HZB 遮挡：可见 %u / 16\n", count_occluded);
            check(count_occluded < count_all, "HZB 遮挡剔除生效（可见 cluster 减少）");
            check(occluded_pixels.size() == normal_pixels.size() &&
                      std::memcmp(occluded_pixels.data(), normal_pixels.data(),
                                  occluded_pixels.size()) == 0,
                  "HZB 遮挡剔除后像素与无 cluster 场景一致（剔除不改变画面）");

            // 移除遮挡物，恢复后续用例场景
            scene.destroyEntity(occluder_handle);
            scene.collect();
        }

        // 4. 相机背对平面：全部 cluster 剔除，无绘制
        camera.setPosition({4.0f, 20.0f, 4.0f});
        camera.setTarget({4.0f, 20.0f, 30.0f});
        const gfx::RendererStats behind_stats = render_frame();
        check(behind_stats.cluster_visible_ == 0 && behind_stats.draw_calls_ == 0,
              "相机背对平面时全部 cluster 剔除且无绘制");

        // 4.5 GPU 路径背对：实体已被收集阶段视锥剔除（GPU 剔除不运行），画面为背景。
        // 计数缓冲保留上一次 GPU 剔除结果，因此这里只断言像素。
        {
            render_frame();
            device->readTexture(*color_target, pixels);
            const std::size_t center = (64U * 128U + 64U) * 4U;
            check(static_cast<int>(pixels[center]) == 0, "GPU 剔除：背对时中心像素为背景");
        }

        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
        if (g_failures == 0) {
            std::printf("[OK] cluster_mesh 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
