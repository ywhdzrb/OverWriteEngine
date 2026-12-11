// GPU cluster LOD 测试：cluster_cull.compute 按相机距离选择简化索引
// （组合索引缓冲 = mesh 索引 + LOD 索引），验证：
//   - GPU 剔除基准（关闭 LOD）稳定
//   - 开启 LOD 后与基准像素差异（简化几何可见）
//   - GPU LOD 与 CPU 逐簇 LOD 渲染逐像素一致（两条路径同一数据）
//   - 可见簇计数不受 LOD 开关影响（只换索引，不换剔除）
//   - 关闭 LOD 恢复基准

#include <ow/gfx/camera.hpp>
#include <ow/gfx/clusterized_mesh.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

constexpr int kGrid = 8;  // 8x8 网格（128 三角形），每簇 8 三角形

// 高度函数：起伏曲面让 cluster 简化产生可见的轮廓/法线变化
float heightAt(float x, float z) {
    return 0.8f * std::sin(x * 1.1f) * std::cos(z * 0.9f);
}

std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makePlane() {
    std::vector<ow::gfx::Vertex> vertices;
    vertices.reserve((kGrid + 1) * (kGrid + 1));
    for (int z = 0; z <= kGrid; ++z) {
        for (int x = 0; x <= kGrid; ++x) {
            ow::gfx::Vertex vertex;
            vertex.position_ = {static_cast<float>(x), heightAt(static_cast<float>(x),
                                                               static_cast<float>(z)),
                                static_cast<float>(z)};
            const float dx = heightAt(vertex.position_.x + 0.01f, vertex.position_.z) -
                             heightAt(vertex.position_.x - 0.01f, vertex.position_.z);
            const float dz = heightAt(vertex.position_.x, vertex.position_.z + 0.01f) -
                             heightAt(vertex.position_.x, vertex.position_.z - 0.01f);
            vertex.normal_ = glm::normalize(glm::vec3(-dx, 0.02f, -dz));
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
                    const std::uint32_t base =
                        static_cast<std::uint32_t>(z * (kGrid + 1) + x);
                    const std::uint32_t row = kGrid + 1;
                    indices.insert(indices.end(),
                                   {base, base + 1, base + row + 1,
                                    base, base + row + 1, base + row});
                }
            }
        }
    }
    return {std::move(vertices), std::move(indices)};
}

std::size_t differingPixels(const std::vector<std::byte>& left,
                            const std::vector<std::byte>& right) {
    std::size_t count = 0;
    for (std::size_t i = 0; i + 3 < left.size(); i += 4) {
        if (left[i] != right[i] || left[i + 1] != right[i + 1] ||
            left[i + 2] != right[i + 2]) {
            ++count;
        }
    }
    return count;
}

} // namespace

int main() {
    using namespace ow;

    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过 GPU cluster LOD 测试\n");
        return 0;
    }

    gfx::Platform platform;
    gfx::Window window("OW GPU cluster LOD 测试", 64, 64);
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
    std::vector<std::uint32_t> lod_indices;
    const std::vector<gfx::MeshCluster> clusters =
        gfx::buildMeshClusters(vertices, indices, 8, &lod_indices, 0.4f);
    check(clusters.size() == 16, "128 三角形按 8/簇拆成 16 个局部 cluster");
    check(!lod_indices.empty(), "生成 cluster LOD 索引");

    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = glm::vec3(0.9f);
    material->double_sided_ = true;

    const auto mesh = std::make_shared<gfx::Mesh>(*device, vertices, indices);
    scene::Scene scene;
    const auto handle = scene.createEntity();
    gfx::MeshComponent component;
    component.mesh_ = mesh;
    component.material_ = material;
    component.clusters_ = clusters;
    component.cluster_lod_indices_ = lod_indices;
    scene.getEntity(handle)->add<gfx::MeshComponent>(std::move(component));

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 100.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({4.0f, 6.0f, 10.0f});
    camera.setTarget({4.0f, 0.5f, 4.0f});

    gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setGpuClusterCulling(true);  // 默认即 GPU 路径，显式声明
    renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.2f);
    renderer.setSunDirection({0.3f, -1.0f, 0.2f});
    renderer.setAmbient({0.3f, 0.3f, 0.3f});

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {256, 256};
    color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
    const auto color_target = device->createRenderTarget(color_desc);
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {256, 256};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_target = device->createRenderTarget(depth_desc);

    const auto render_frame = [&]() {
        device->beginFrame();
        rhi::RenderTarget* targets[] = {color_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.depth_target_ = depth_target.get();
        pass.clear_depth_ = true;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        // GPU 剔除的 compute 必须在 pass 外提交（调用方职责）
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        rhi::CommandList& commands = device->commandList();
        commands.beginPass(pass);
        renderer.render(commands, {256, 256}, scene, camera);
        commands.endPass();
        device->endFrame();
        device->waitIdle();
        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        return pixels;
    };
    // GPU 剔除按帧槽记录算好的可见计数：跑满一轮帧槽再读回
    const auto render_frames = [&](int count) {
        std::vector<std::byte> pixels;
        for (int i = 0; i < count; ++i) {
            pixels = render_frame();
        }
        return pixels;
    };

    const std::vector<std::byte> base = render_frames(4);
    const std::vector<std::byte> base_again = render_frames(4);
    check(differingPixels(base, base_again) == 0, "GPU 剔除基准渲染稳定");
    const std::uint32_t visible_base = renderer.debugClusterVisibleCount(handle);
    std::printf("[INFO] GPU 可见簇：%u\n", visible_base);
    check(visible_base == clusters.size(), "GPU 剔除全部 16 簇可见");

    renderer.setClusterLodDistance(1.0f);  // 相机距离 ~10m，全部走 LOD
    const std::vector<std::byte> gpu_lod = render_frames(4);
    const std::size_t gpu_changed = differingPixels(base, gpu_lod);
    std::printf("[INFO] GPU LOD 像素差异：%zu\n", gpu_changed);
    check(gpu_changed > 50, "GPU 剔除路径切换简化索引改变渲染");
    const std::uint32_t visible_lod = renderer.debugClusterVisibleCount(handle);
    std::printf("[INFO] GPU LOD 可见簇：%u\n", visible_lod);
    check(visible_lod == visible_base, "LOD 切换不影响 GPU 可见簇计数");

    // CPU 逐簇路径（同一 LOD 数据）：应与 GPU LOD 渲染逐像素一致
    renderer.setGpuClusterCulling(false);
    const std::vector<std::byte> cpu_lod = render_frames(4);
    const std::size_t path_diff = differingPixels(gpu_lod, cpu_lod);
    std::printf("[INFO] GPU/CPU LOD 路径像素差：%zu\n", path_diff);
    check(path_diff == 0, "GPU 与 CPU 的 cluster LOD 渲染一致");
    renderer.setGpuClusterCulling(true);

    renderer.setClusterLodDistance(0.0f);
    const std::vector<std::byte> restored = render_frames(4);
    check(differingPixels(base, restored) == 0, "关闭 LOD 恢复 GPU 基准");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] GPU cluster LOD 全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
